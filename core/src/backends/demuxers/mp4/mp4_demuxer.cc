#define LOG_TAG "mp4"

#include "backends/demuxers/mp4/mp4_demuxer.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <new>
#include <string_view>

#include "backends/demuxers/mp4/mp4_fragments.h"
#include "backends/demuxers/mp4/mp4_moov.h"
#include "backends/demuxers/mp4/mp4_subtitle.h"
#include "base/log.h"
#include "base/url.h"
#include "media/error.h"
#include "media/subtitle_image.h"

namespace lychee {

namespace {

// The moov box of a file with hours of video is a few MB; anything far
// larger is not a file this demuxer can read.
constexpr uint64_t kMaxMoovSize = 256 << 20;

}  // namespace

using mp4::FourCC;
using mp4::LoadResult;
using mp4::Reader;
using mp4::Sample;
using mp4::Track;

Mp4Demuxer::Mp4Demuxer() = default;
Mp4Demuxer::~Mp4Demuxer() = default;

mp4::IoContext Mp4Demuxer::MakeIo() {
  return {source_.get(), file_size_, aborted_,
          interrupted_,  &read_end_, &error_};
}

bool Mp4Demuxer::Open(const std::string& url, std::string* error) {
  std::unique_ptr<DataSource> source = OpenDataSource(url, error);
  if (!source) {
    return false;
  }
  return Open(std::move(source), error, url);
}

bool Mp4Demuxer::Open(std::unique_ptr<DataSource> source,
                      std::string* error,
                      const std::string& base_url,
                      DataSourceOpener opener) {
  base_url_ = base_url;
  opener_ = opener ? std::move(opener)
                   : [](const std::string& url, std::string* why) {
                       return OpenDataSource(url, why);
                     };
  {
    std::lock_guard<std::mutex> lock(source_mutex_);
    source_ = std::move(source);
    if (aborted_) {
      source_->Interrupt();
    }
  }
  int64_t file_size = -1;
  int64_t offset = 0;
  bool first = true;
  for (;;) {
    if (aborted_) {
      *error = "aborted";
      return false;
    }
    uint8_t header[16];
    const mp4::IoContext io = MakeIo();
    LoadResult header_result = mp4::ReadFully(io, offset, header, 8);
    if (header_result != LoadResult::kLoaded) {
      *error =
          header_result == LoadResult::kEnd
              ? "no moov box: not an MP4 file"
              : (header_result == LoadResult::kAborted ? "aborted" : error_);
      return false;
    }
    if (first) {
      file_size = source_->size();
    }
    Reader reader(header, 8);
    uint64_t size = reader.U32();
    uint32_t type = reader.U32();
    uint64_t header_size = 8;
    if (size == 1) {
      header_result = mp4::ReadFully(io, offset + 8, header + 8, 8);
      if (header_result != LoadResult::kLoaded) {
        *error =
            header_result == LoadResult::kEnd
                ? "truncated MP4 box header"
                : (header_result == LoadResult::kAborted ? "aborted" : error_);
        return false;
      }
      Reader extended(header + 8, 8);
      size = extended.U64();
      header_size = 16;
    } else if (size == 0 && file_size > 0) {
      size = static_cast<uint64_t>(file_size - offset);
    }
    if (first) {
      static const uint32_t kFirst[] = {FourCC("ftyp"), FourCC("moov"),
                                        FourCC("free"), FourCC("wide"),
                                        FourCC("mdat"), FourCC("skip")};
      if (std::find(std::begin(kFirst), std::end(kFirst), type) ==
          std::end(kFirst)) {
        *error = "not an MP4 file";
        return false;
      }
      first = false;
    }
    if (!reader.ok() || size < header_size ||
        size > static_cast<uint64_t>(INT64_MAX - offset)) {
      *error = "malformed MP4 box";
      return false;
    }
    if (type == FourCC("moof")) {
      *error = "moof box before the moov box";
      return false;
    }
    if (type == FourCC("moov")) {
      if (size > kMaxMoovSize) {
        *error = "moov box too large";
        return false;
      }
      if (file_size > 0 && size > static_cast<uint64_t>(file_size - offset)) {
        *error = "truncated moov box";
        return false;
      }
      file_size_ = file_size;
      try {
        std::vector<uint8_t> moov(size - header_size);
        LoadResult result =
            mp4::ReadFully(MakeIo(), offset + static_cast<int64_t>(header_size),
                           moov.data(), moov.size());
        if (result != LoadResult::kLoaded) {
          *error = result == LoadResult::kEnd ? "truncated moov box" : error_;
          return false;
        }
        mp4::MoovResult parsed;
        if (!mp4::ParseMoov(moov.data(), moov.size(), file_size_, &parsed,
                            error)) {
          return false;
        }
        moov.clear();
        moov.shrink_to_fit();
        media_info_ = std::move(parsed.media_info);
        tracks_ = std::move(parsed.tracks);
        if (parsed.fragmented) {
          fragments_ = std::make_unique<mp4::FragmentState>(
              parsed.fragment_duration, offset + static_cast<int64_t>(size));
          if (!fragments_->Open(MakeIo(), &media_info_, &tracks_, error)) {
            return false;
          }
        }
      } catch (const std::bad_alloc&) {
        *error = "out of memory for the sample tables";
        return false;
      }
      int64_t start = kInfiniteTime;
      for (const Track& track : tracks_) {
        if (!track.samples.empty()) {
          start = std::min(start, track.samples.front().pts());
        }
      }
      media_info_.start_time =
          start == kInfiniteTime ? 0 : std::max<int64_t>(start, 0);
      media_info_.seekable = file_size > 0;
      return true;
    }
    offset += static_cast<int64_t>(size);
  }
}

bool Mp4Demuxer::ReadSubtitleResource(std::string_view uri,
                                      std::vector<uint8_t>* bytes) {
  if (aborted()) return false;
  std::string base = source_->url();
  if (base.empty()) base = base_url_;
  if (base.empty() || uri.empty() || uri.size() > 4096) return false;
  const std::string url = ResolveUrl(base, std::string(uri));
  if (!MayOpenReference(base, url)) return false;
  std::string why;
  auto source = opener_(url, &why);
  if (!source) return false;
  {
    std::lock_guard<std::mutex> lock(source_mutex_);
    if (aborted()) return false;
    subtitle_resource_ = std::move(source);
  }
  uint8_t chunk[16384];
  bool ok = true;
  for (;;) {
    const int64_t got = subtitle_resource_->Read(
        static_cast<int64_t>(bytes->size()), chunk, sizeof(chunk));
    if (got <= 0) {
      ok = got == 0;
      break;
    }
    if (static_cast<size_t>(got) > kMaxSubtitlePngBytes - bytes->size()) {
      ok = false;
      break;
    }
    bytes->insert(bytes->end(), chunk, chunk + got);
  }
  {
    std::lock_guard<std::mutex> lock(source_mutex_);
    subtitle_resource_.reset();
  }
  return ok;
}

void Mp4Demuxer::SetEnabledStreams(const std::vector<int>& stream_indices) {
  for (Track& track : tracks_) {
    track.enabled = false;
  }
  for (int index : stream_indices) {
    if (index >= 0 && index < static_cast<int>(tracks_.size())) {
      tracks_[index].enabled = true;
    }
  }
  for (Track& track : tracks_) {
    if (!track.enabled) {
      track.run = {};
    }
  }
  std::erase_if(subtitle_packets_, [this](const EncodedPacket& packet) {
    return !tracks_[packet.stream_index].enabled;
  });
}

DemuxerReadResult Mp4Demuxer::Fail(int64_t at,
                                   const char* reason,
                                   const char* detail) {
  char message[160];
  snprintf(
      message, sizeof(message), reason, (at - media_info_.start_time) / 1e6,
      media_info_.duration == kNoTimestamp ? 0.0 : media_info_.duration / 1e6);
  error_ = message;
  LOGE("%s%s%s", message, *detail ? ": " : "", detail);
  return DemuxerReadResult::kError;
}

bool Mp4Demuxer::ReadFromRun(Track* track, uint8_t* data) {
  constexpr int64_t kNearBehind = 1 << 20;
  constexpr int64_t kNearAhead = 512 << 10;
  constexpr uint64_t kMaxRun = 4 << 20;
  const Sample& sample = track->samples[track->next];
  auto in_run = [track](const Sample& s) {
    return !track->run.empty() && s.offset >= track->run_offset &&
           s.offset - track->run_offset <= track->run.size() &&
           s.size <= track->run.size() - (s.offset - track->run_offset);
  };
  if (!in_run(sample)) {
    track->run.clear();
    track->run.shrink_to_fit();
    const auto offset = static_cast<int64_t>(sample.offset);
    if (read_end_ < 0 || (offset >= read_end_ - kNearBehind &&
                          offset <= read_end_ + kNearAhead)) {
      return false;
    }
    uint64_t end = sample.offset + sample.size;
    for (size_t i = track->next + 1; i < track->samples.size(); ++i) {
      const Sample& next = track->samples[i];
      if (next.offset != end || end + next.size - sample.offset > kMaxRun) {
        break;
      }
      end += next.size;
    }
    if (end - sample.offset <= sample.size) {
      return false;
    }
    try {
      track->run.resize(end - sample.offset);
    } catch (const std::bad_alloc&) {
      return false;
    }
    track->run_offset = sample.offset;
    if (mp4::ReadFully(MakeIo(), offset, track->run.data(),
                       track->run.size()) != LoadResult::kLoaded) {
      track->run.clear();
      return false;
    }
  }
  std::memcpy(data, track->run.data() + (sample.offset - track->run_offset),
              sample.size);
  return true;
}

DemuxerReadResult Mp4Demuxer::Read(EncodedPacket* packet) {
  if (aborted()) {
    return DemuxerReadResult::kAborted;
  }
  for (;;) {
    if (fragments_) {
      LoadResult result = fragments_->Fill(MakeIo(), &tracks_);
      if (result == LoadResult::kAborted) {
        return DemuxerReadResult::kAborted;
      }
      if (result == LoadResult::kError) {
        LOGE("%s", error_.c_str());
        return DemuxerReadResult::kError;
      }
    }
    int index = -1;
    for (size_t i = 0; i < tracks_.size(); ++i) {
      const Track& track = tracks_[i];
      if (!track.enabled || track.next >= track.samples.size()) {
        continue;
      }
      if (index < 0 || track.samples[track.next].dts <
                           tracks_[index].samples[tracks_[index].next].dts) {
        index = static_cast<int>(i);
      }
    }
    if (!subtitle_packets_.empty() &&
        (index < 0 || subtitle_packets_.front().dts <=
                          tracks_[index].samples[tracks_[index].next].dts)) {
      *packet = std::move(subtitle_packets_.front());
      subtitle_packets_.pop_front();
      return DemuxerReadResult::kOk;
    }
    if (index < 0) {
      return DemuxerReadResult::kEndOfStream;
    }
    Track& track = tracks_[index];
    const Sample& sample = track.samples[track.next];

    class Buffer : public PacketBuffer {
     public:
      explicit Buffer(size_t size) : bytes_(size + kPacketPadding) {
        data_ = bytes_.data();
        size_ = size;
      }
      uint8_t* writable() { return bytes_.data(); }

     private:
      std::vector<uint8_t> bytes_;
    };
    const char* kEnded =
        "input ended at %.3f s, before its duration of %.3f s "
        "(truncated file or lost connection)";
    if (sample.size > mp4::kMaxSampleSize) {
      return Fail(sample.pts(),
                  "sample at %.3f s (of %.3f s) is too large: corrupt file",
                  "");
    }
    if (file_size_ > 0 &&
        (sample.offset > static_cast<uint64_t>(file_size_) ||
         sample.size > static_cast<uint64_t>(file_size_) - sample.offset)) {
      Fail(sample.pts(), kEnded, "");
      error_ = TagError(ErrorKind::kEndedEarly, error_);
      return DemuxerReadResult::kError;
    }
    std::shared_ptr<Buffer> buffer;
    try {
      buffer = std::make_shared<Buffer>(sample.size);
    } catch (const std::bad_alloc&) {
      return Fail(sample.pts(),
                  "out of memory for the sample at %.3f s (of %.3f s)", "");
    }
    size_t filled = ReadFromRun(&track, buffer->writable()) ? sample.size : 0;
    while (filled < sample.size) {
      int64_t n =
          source_->Read(static_cast<int64_t>(sample.offset + filled),
                        buffer->writable() + filled, sample.size - filled);
      if (n < 0 && (aborted() || source_->interrupted())) {
        return DemuxerReadResult::kAborted;
      }
      if (n <= 0) {
        const std::string cause = n < 0 ? source_->error() : "";
        Fail(sample.pts(), kEnded, cause.c_str());
        error_ = ErrorTagOf(cause) + ErrorTag(ErrorKind::kEndedEarly) + error_;
        return DemuxerReadResult::kError;
      }
      filled += static_cast<size_t>(n);
      read_end_ = static_cast<int64_t>(sample.offset + filled);
    }
    packet->stream_index = index;
    packet->pts = sample.pts();
    packet->dts = sample.dts;
    packet->duration = sample.duration;
    packet->keyframe =
        track.classify
            ? IsKeyframe(&track, track.next,
                         track.nal.Classify(buffer->data(), sample.size))
            : sample.sync;
    packet->end_of_stream = false;
    packet->boundary = false;
    packet->buffer = std::move(buffer);
    track.next++;
    if (!track.subtitle_format.empty()) {
      std::vector<SubtitleCue> cues;
      const int64_t subtitle_offset =
          track.empty - mp4::Rescale(track.media_time, track.timescale);
      std::string_view xml(
          reinterpret_cast<const char*>(packet->buffer->data()),
          packet->buffer->size());
      auto table = track.subsamples.find(sample.offset);
      std::vector<std::string_view> resources;
      if (table != track.subsamples.end()) {
        size_t at = 0;
        for (uint32_t size : table->second) {
          resources.push_back(xml.substr(at, size));
          at += size;
        }
        xml = resources[0];
      }
      auto resource = [&](std::string_view uri, std::vector<uint8_t>* bytes) {
        constexpr std::string_view kUrn = "urn:mpeg:14496-30:subs:";
        if (uri.starts_with(kUrn)) {
          uri.remove_prefix(kUrn.size());
          size_t idx = 0;
          const auto [end, ec] =
              std::from_chars(uri.data(), uri.data() + uri.size(), idx);
          if (ec != std::errc() || end != uri.data() + uri.size() || idx == 0 ||
              idx >= resources.size() ||
              resources[idx].size() > kMaxSubtitlePngBytes)
            return false;
          bytes->assign(resources[idx].begin(), resources[idx].end());
          return true;
        }
        return ReadSubtitleResource(uri, bytes);
      };
      const bool parsed = ParseMp4Subtitle(track.subtitle_format, xml,
                                           packet->pts - subtitle_offset,
                                           packet->duration, &cues, resource);
      if (aborted()) return DemuxerReadResult::kAborted;
      if (!parsed) {
        return Fail(packet->pts,
                    "invalid subtitle sample at %.3f s (of %.3f s)", "");
      }
      if (cues.size() + subtitle_packets_.size() > 4096) {
        return Fail(packet->pts, "too many subtitle cues at %.3f s (of %.3f s)",
                    "");
      }
      for (const SubtitleCue& cue : cues) {
        EncodedPacket text;
        text.stream_index = index;
        text.pts = text.dts = cue.start + subtitle_offset;
        text.duration = cue.end - cue.start;
        text.keyframe = true;
        if (track.subtitle_format == "stpp") {
          text.buffer = PackSubtitleCue(cue);
          if (!text.buffer)
            return Fail(text.pts,
                        "subtitle cue too large at %.3f s (of %.3f s)", "");
        } else {
          std::string payload;
          for (char c : cue.text) {
            if (c == '&') {
              payload += "&amp;";
            } else if (c == '<') {
              payload += "&lt;";
            } else if (c == '>') {
              payload += "&gt;";
            } else {
              payload += c;
            }
          }
          text.buffer = PacketBuffer::Copy(
              reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
        }
        auto at = std::upper_bound(
            subtitle_packets_.begin(), subtitle_packets_.end(), text.dts,
            [](int64_t time, const EncodedPacket& p) { return time < p.dts; });
        subtitle_packets_.insert(at, std::move(text));
      }
      continue;
    }
    return DemuxerReadResult::kOk;
  }
}

bool Mp4Demuxer::IsKeyframe(Track* track,
                            size_t index,
                            AnnexBConverter::Picture picture) {
  Sample& sample = track->samples[index];
  bool keyframe = sample.sync;
  if (picture == AnnexBConverter::Picture::kKeyframe) {
    keyframe = true;
  } else if (picture == AnnexBConverter::Picture::kInter) {
    keyframe = false;
  }
  if (keyframe != static_cast<bool>(sample.sync)) {
    if (!track->sync_wrong) {
      LOGW(
          "the video sample at %.3f s is %sa keyframe, though the file "
          "says otherwise: going by its slices",
          static_cast<double>(sample.pts()) / kMicrosPerSecond,
          keyframe ? "" : "not ");
    }
    track->sync_wrong = true;
    sample.sync = keyframe;
  }
  return keyframe;
}

AnnexBConverter::Picture Mp4Demuxer::Probe(const Track& track, size_t index) {
  using Picture = AnnexBConverter::Picture;
  const Sample& sample = track.samples[index];
  const auto length_size = static_cast<size_t>(track.nal.length_size());
  constexpr size_t kHead = 8;
  uint64_t pos = 0;
  const mp4::IoContext io = MakeIo();
  for (int unit = 0; unit < 16 && pos + length_size < sample.size; ++unit) {
    uint8_t head[4 + kHead];
    const auto want = static_cast<size_t>(
        std::min<uint64_t>(length_size + kHead, sample.size - pos));
    if (mp4::ReadFully(io, static_cast<int64_t>(sample.offset + pos), head,
                       want) != LoadResult::kLoaded) {
      return Picture::kUnknown;
    }
    uint64_t length = 0;
    for (size_t i = 0; i < length_size; ++i) {
      length = (length << 8) | head[i];
    }
    if (length == 0 || length > sample.size - pos - length_size) {
      return Picture::kUnknown;
    }
    const Picture picture = AnnexBConverter::ClassifyNal(
        head + length_size,
        static_cast<size_t>(std::min<uint64_t>(length, want - length_size)),
        track.nal.hevc());
    if (picture != Picture::kUnknown) {
      return picture;
    }
    pos += length_size + length;
  }
  return Picture::kUnknown;
}

size_t Mp4Demuxer::KeyframeBySlices(Track* track,
                                    int64_t time,
                                    size_t fallback) {
  using Picture = AnnexBConverter::Picture;
  const std::vector<Sample>& samples = track->samples;
  constexpr size_t kMaxProbes = 2048;
  auto end = static_cast<size_t>(
      std::partition_point(samples.begin(), samples.end(),
                           [time](const Sample& s) { return s.dts <= time; }) -
      samples.begin());
  for (size_t probes = 0; end > 0 && probes < kMaxProbes; ++probes) {
    const size_t j = --end;
    if (samples[j].pts() > time) {
      continue;
    }
    const Picture picture = Probe(*track, j);
    if (aborted()) {
      return fallback;
    }
    if (picture == Picture::kKeyframe || picture == Picture::kIntra) {
      IsKeyframe(track, j, picture);
      return j;
    }
  }
  return end == 0 ? 0 : fallback;
}

bool Mp4Demuxer::Seek(int64_t time) {
  subtitle_packets_.clear();
  ClearInterrupt();
  if (fragments_) {
    return fragments_->Seek(MakeIo(), &tracks_, time);
  }
  int64_t target = kNoTimestamp;
  for (size_t i = 0; i < tracks_.size(); ++i) {
    if (media_info_.streams[i].type != MediaType::kVideo) {
      continue;
    }
    Track& track = tracks_[i];
    const std::vector<Sample>& samples = track.samples;
    size_t keyframe = samples.size();
    if (tracks_[i].all_sync) {
      auto after = std::partition_point(
          samples.begin(), samples.end(),
          [time](const Sample& s) { return s.pts() <= time; });
      keyframe = after == samples.begin()
                     ? 0
                     : static_cast<size_t>(after - samples.begin()) - 1;
    } else if (const std::vector<uint32_t>& keyframes = tracks_[i].keyframes;
               !keyframes.empty()) {
      auto after = std::partition_point(
          keyframes.begin(), keyframes.end(),
          [&](uint32_t j) { return samples[j].pts() <= time; });
      keyframe = after == keyframes.begin() ? keyframes.front() : *(after - 1);
    }
    if (track.classify && keyframe < samples.size()) {
      if (!track.sync_wrong) {
        IsKeyframe(&track, keyframe, Probe(track, keyframe));
      }
      if (track.sync_wrong) {
        keyframe = KeyframeBySlices(&track, time, keyframe);
      }
    }
    track.next = keyframe;
    if (target == kNoTimestamp && tracks_[i].enabled &&
        keyframe < samples.size()) {
      target = samples[keyframe].pts();
    }
  }
  if (target == kNoTimestamp) {
    target = time;
  }
  for (size_t i = 0; i < tracks_.size(); ++i) {
    if (media_info_.streams[i].type == MediaType::kVideo) {
      continue;
    }
    const std::vector<Sample>& samples = tracks_[i].samples;
    auto after =
        std::upper_bound(samples.begin(), samples.end(), target,
                         [](int64_t t, const Sample& s) { return t < s.dts; });
    size_t next = after == samples.begin()
                      ? 0
                      : static_cast<size_t>(after - samples.begin()) - 1;
    if (media_info_.streams[i].type == MediaType::kAudio && next > 0) {
      next--;
    }
    tracks_[i].next = next;
  }
  return true;
}

void Mp4Demuxer::Interrupt() {
  std::lock_guard<std::mutex> lock(source_mutex_);
  interrupted_ = true;
  if (source_) {
    source_->Interrupt();
  }
  if (subtitle_resource_) subtitle_resource_->Interrupt();
}

void Mp4Demuxer::ClearInterrupt() {
  std::lock_guard<std::mutex> lock(source_mutex_);
  interrupted_ = false;
  if (source_ && !aborted_) {
    source_->ClearInterrupt();
  }
}

void Mp4Demuxer::Abort() {
  aborted_ = true;
  std::lock_guard<std::mutex> lock(source_mutex_);
  if (source_) {
    source_->Interrupt();
  }
  if (subtitle_resource_) subtitle_resource_->Interrupt();
}

}  // namespace lychee
