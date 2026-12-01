#define LOG_TAG "mp4"

#include "backends/demuxers/mp4/mp4_fragments.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <utility>

#include "base/log.h"
#include "media/error.h"
#include "media/util/sidx.h"

namespace lychee {

namespace mp4 {

namespace {

// SeekPoint::offset of the moov's own samples.
constexpr int64_t kMoovSamples = -1;

// trun and tfhd flags (ISO/IEC 14496-12 8.8.7, 8.8.8).
constexpr uint32_t kTfhdBaseDataOffset = 0x1;
constexpr uint32_t kTfhdSampleDescription = 0x2;
constexpr uint32_t kTfhdDefaultDuration = 0x8;
constexpr uint32_t kTfhdDefaultSize = 0x10;
constexpr uint32_t kTfhdDefaultFlags = 0x20;
constexpr uint32_t kTfhdDefaultBaseIsMoof = 0x20000;
constexpr uint32_t kTrunDataOffset = 0x1;
constexpr uint32_t kTrunFirstSampleFlags = 0x4;
constexpr uint32_t kTrunDuration = 0x100;
constexpr uint32_t kTrunSize = 0x200;
constexpr uint32_t kTrunFlags = 0x400;
constexpr uint32_t kTrunCompositionOffset = 0x800;
constexpr uint32_t kSampleIsNonSync = 0x10000;

}  // namespace

FragmentState::FragmentState(int64_t fragment_duration,
                             int64_t first_fragment_offset)
    : fragment_duration_(fragment_duration),
      first_fragment_offset_(first_fragment_offset) {}

bool FragmentState::Open(const IoContext& io,
                         MediaInfo* media_info,
                         std::vector<Track>* tracks,
                         std::string* error) {
  seek_track_ = std::max(media_info->default_video_stream, 0);
  int64_t moov_end = kNoTimestamp;
  for (Track& track : *tracks) {
    track.moov_samples = track.samples;
    track.decode_time = track.moov_decode_time;
    scan_decode_times_.push_back(track.moov_decode_time);
    for (const Sample& sample : track.samples) {
      moov_end = std::max(moov_end, sample.pts() + sample.duration);
    }
  }
  scan_offset_ = first_fragment_offset_;
  if (io.file_size > 0 && !ReadMfra(io, *tracks)) {
    ReadSidx(io, *tracks);
  }
  if (io.Stopped()) {
    *error = "aborted";
    return false;
  }
  const bool moov_samples = !(*tracks)[seek_track_].moov_samples.empty();
  if (moov_samples) {
    const std::vector<Sample>& samples = (*tracks)[seek_track_].moov_samples;
    auto sync = std::find_if(samples.begin(), samples.end(),
                             [](const Sample& s) { return s.sync; });
    seek_points_.insert(
        seek_points_.begin(),
        {sync == samples.end() ? 0 : sync->pts(), kMoovSamples});
  }
  LoadResult result = StartAt(
      io, tracks, moov_samples ? kMoovSamples : first_fragment_offset_, 0);
  if (result == LoadResult::kLoaded) {
    result = Fill(io, tracks);
  }
  if (result == LoadResult::kLoaded && fragment_duration_ == kNoTimestamp &&
      io.file_size > 0) {
    if (index_complete_) {
      int64_t offset = first_fragment_offset_;
      std::vector<int64_t> decode_times = scan_decode_times_;
      if (!seek_points_.empty() && seek_points_.back().offset != kMoovSamples) {
        offset = seek_points_.back().offset;
        decode_times = DecodeTimesAt(*tracks, seek_points_.back().time);
      }
      result = Scan(io, tracks, &offset, &decode_times, kInfiniteTime, false);
    } else if (!ReadLastFragments(io, tracks)) {
      result = io.Stopped() ? LoadResult::kAborted
                            : ScanIndex(io, tracks, kInfiniteTime);
    }
  }
  if (result == LoadResult::kAborted || result == LoadResult::kError) {
    *error = result == LoadResult::kAborted ? "aborted" : *io.error;
    return false;
  }
  if (fragment_duration_ != kNoTimestamp) {
    media_info->duration = fragment_duration_;
  } else if (fragment_end_ != kNoTimestamp || moov_end != kNoTimestamp) {
    media_info->duration = std::max(fragment_end_, moov_end);
  }
  LOGI(
      "fragmented: %zu seek points%s, duration %.3f s", seek_points_.size(),
      index_complete_ ? "" : " so far",
      media_info->duration == kNoTimestamp ? -1.0 : media_info->duration / 1e6);
  return true;
}

bool FragmentState::ReadMfra(const IoContext& io,
                             const std::vector<Track>& tracks) {
  uint8_t tail[16];
  if (io.file_size < 16 || ReadFully(io, io.file_size - 16, tail,
                                     sizeof(tail)) != LoadResult::kLoaded) {
    return false;
  }
  Reader mfro(tail, sizeof(tail));
  uint32_t mfro_size = mfro.U32();
  uint32_t mfro_type = mfro.U32();
  mfro.Skip(4);
  uint64_t size = mfro.U32();
  if (mfro_size != 16 || mfro_type != FourCC("mfro") || size < 16 ||
      size > kMaxIndexSize || size > static_cast<uint64_t>(io.file_size)) {
    return false;
  }
  std::vector<uint8_t> mfra(size);
  const int64_t offset = io.file_size - static_cast<int64_t>(size);
  if (ReadFully(io, offset, mfra.data(), mfra.size()) != LoadResult::kLoaded) {
    return false;
  }
  std::vector<Box> boxes = Children(mfra.data(), mfra.size());
  if (boxes.size() != 1 || boxes[0].type != FourCC("mfra")) {
    return false;
  }
  const Track& track = tracks[seek_track_];
  std::vector<SeekPoint> points;
  for (const Box& tfra : Children(boxes[0].payload, boxes[0].payload_size)) {
    if (tfra.type != FourCC("tfra")) {
      continue;
    }
    Reader reader(tfra.payload, tfra.payload_size);
    int version = reader.U8();
    reader.Skip(3);
    if (reader.U32() != track.id) {
      continue;
    }
    uint32_t lengths = reader.U32();
    uint32_t count = reader.U32();
    const size_t numbers =
        ((lengths >> 4) & 3) + ((lengths >> 2) & 3) + (lengths & 3) + 3;
    for (uint32_t i = 0; i < count && reader.ok(); ++i) {
      int64_t time =
          static_cast<int64_t>(version == 1 ? reader.U64() : reader.U32());
      auto moof =
          static_cast<int64_t>(version == 1 ? reader.U64() : reader.U32());
      reader.Skip(numbers);
      if (reader.ok() && moof >= first_fragment_offset_ && moof < offset) {
        points.push_back(
            {Rescale(ClampTicks(time) - track.media_time, track.timescale) +
                 track.empty,
             moof});
      }
    }
  }
  if (points.empty()) {
    return false;
  }
  std::stable_sort(
      points.begin(), points.end(),
      [](const SeekPoint& a, const SeekPoint& b) { return a.time < b.time; });
  seek_points_ = std::move(points);
  index_complete_ = true;
  return true;
}

void FragmentState::ReadSidx(const IoContext& io,
                             const std::vector<Track>& tracks) {
  int64_t offset = first_fragment_offset_;
  for (int boxes = 0; boxes < 16; ++boxes) {
    uint32_t type;
    uint64_t size;
    uint64_t header;
    if (ReadBoxHeader(io, offset, &type, &size, &header) !=
            LoadResult::kLoaded ||
        type == FourCC("moof") || type == FourCC("mdat")) {
      return;
    }
    const int64_t box_offset = offset;
    offset += static_cast<int64_t>(size);
    if (type != FourCC("sidx") || size > kMaxIndexSize) {
      continue;
    }
    std::vector<uint8_t> sidx_bytes(size - header);
    if (ReadFully(io, box_offset + static_cast<int64_t>(header),
                  sidx_bytes.data(),
                  sidx_bytes.size()) != LoadResult::kLoaded) {
      return;
    }
    SidxBox sidx;
    if (!ParseSidxPayload(sidx_bytes.data(), sidx_bytes.size(), offset,
                          &sidx)) {
      return;
    }
    auto track = std::find_if(
        tracks.begin(), tracks.end(),
        [id = sidx.reference_id](const Track& t) { return t.id == id; });
    if (track == tracks.end() || track - tracks.begin() != seek_track_ ||
        sidx.first_offset > static_cast<uint64_t>(io.file_size)) {
      continue;
    }
    std::vector<SeekPoint> points;
    points.reserve(sidx.entries.size());
    for (const SidxEntry& entry : sidx.entries) {
      if (entry.offset >= io.file_size) {
        return;
      }
      points.push_back({Rescale(entry.pts_ticks, sidx.timescale) -
                            Rescale(track->media_time, track->timescale) +
                            track->empty,
                        entry.offset});
    }
    if (sidx.end_offset != io.file_size || points.empty()) {
      return;
    }
    seek_points_ = std::move(points);
    index_complete_ = true;
    return;
  }
}

bool FragmentState::ReadLastFragments(const IoContext& io,
                                      std::vector<Track>* tracks) {
  constexpr int64_t kTailBytes = 1 << 20;
  constexpr int64_t kMaxTailBytes = 16 << 20;
  std::vector<uint8_t> tail;
  int64_t start = io.file_size;
  for (int64_t want = kTailBytes; want <= kMaxTailBytes; want *= 4) {
    const int64_t from = std::max(first_fragment_offset_, io.file_size - want);
    if (from >= start) {
      return false;
    }
    std::vector<uint8_t> more(static_cast<size_t>(start - from));
    if (ReadFully(io, from, more.data(), more.size()) != LoadResult::kLoaded) {
      return false;
    }
    tail.insert(tail.begin(), more.begin(), more.end());
    start = from;
    auto box_size = [&tail](size_t at, uint64_t* header) -> uint64_t {
      Reader reader(tail.data() + at, tail.size() - at);
      uint64_t size = reader.U32();
      reader.Skip(4);
      *header = 8;
      if (size == 1) {
        size = reader.U64();
        *header = 16;
      } else if (size == 0) {
        size = tail.size() - at;
      }
      return reader.ok() && size >= *header && size <= tail.size() - at ? size
                                                                        : 0;
    };
    int64_t end = kNoTimestamp;
    for (size_t at = tail.size() >= 8 ? tail.size() - 7 : 0; at-- > 0;) {
      if (std::memcmp(tail.data() + at + 4, "moof", 4) != 0) {
        continue;
      }
      uint64_t header;
      const uint64_t size = box_size(at, &header);
      if (size < header + 8 || size > kMaxMoofSize) {
        continue;
      }
      uint64_t next_header;
      if (at + size < tail.size() && box_size(at + size, &next_header) == 0) {
        continue;
      }
      size_t filled = 0;
      for (const Box& child :
           Children(tail.data() + at + header, size - header)) {
        filled += child.size;
      }
      if (filled != size - header) {
        continue;
      }
      std::vector<int64_t> decode_times(tracks->size(), 0);
      MoofSummary summary;
      ParseMoof(io, tail.data() + at, size, start + static_cast<int64_t>(at),
                false, tracks, &decode_times, &summary);
      if (summary.samples == 0) {
        continue;
      }
      if (summary.relative) {
        return false;
      }
      end = std::max(end, summary.end);
    }
    if (end != kNoTimestamp) {
      fragment_end_ = std::max(fragment_end_, end);
      return true;
    }
  }
  return false;
}

LoadResult FragmentState::ReadMoof(const IoContext& io,
                                   int64_t offset,
                                   uint64_t size,
                                   std::vector<uint8_t>* moof) {
  if (size > kMaxMoofSize) {
    *io.error = "moof box too large: corrupt file";
    return LoadResult::kError;
  }
  if (io.file_size > 0 && size > static_cast<uint64_t>(io.file_size - offset)) {
    return LoadResult::kEnd;
  }
  moof->resize(size);
  return ReadFully(io, offset, moof->data(), moof->size());
}

bool FragmentState::ParseMoof(const IoContext& io,
                              const uint8_t* data,
                              size_t size,
                              int64_t offset,
                              bool store,
                              std::vector<Track>* tracks,
                              std::vector<int64_t>* decode_times,
                              MoofSummary* summary) {
  std::vector<Box> boxes = Children(data, size);
  if (boxes.empty()) {
    return true;
  }
  const Box& moof = boxes[0];
  size_t budget = kMaxFragmentSamples;
  uint64_t previous_end = static_cast<uint64_t>(offset);
  bool first_traf = true;
  for (const Box& traf : Children(moof.payload, moof.payload_size)) {
    if (traf.type != FourCC("traf")) {
      continue;
    }
    std::vector<Box> children = Children(traf.payload, traf.payload_size);
    std::optional<Box> tfhd = Find(children, FourCC("tfhd"));
    if (!tfhd) {
      continue;
    }
    Reader header(tfhd->payload, tfhd->payload_size);
    header.Skip(1);
    auto flags = static_cast<uint32_t>(header.Bits(3));
    uint32_t id = header.U32();
    auto track_it = std::find_if(tracks->begin(), tracks->end(),
                                 [id](const Track& t) { return t.id == id; });
    if (!header.ok() || track_it == tracks->end()) {
      continue;
    }
    const size_t index = static_cast<size_t>(track_it - tracks->begin());
    Track& track = *track_it;
    uint64_t base = first_traf || (flags & kTfhdDefaultBaseIsMoof)
                        ? static_cast<uint64_t>(offset)
                        : previous_end;
    if (flags & kTfhdBaseDataOffset) {
      base = header.U64();
    }
    if (flags & kTfhdSampleDescription) {
      header.Skip(4);
    }
    uint32_t default_duration =
        flags & kTfhdDefaultDuration ? header.U32() : track.default_duration;
    uint32_t default_size =
        flags & kTfhdDefaultSize ? header.U32() : track.default_size;
    uint32_t default_flags =
        flags & kTfhdDefaultFlags ? header.U32() : track.default_flags;
    if (!header.ok()) {
      continue;
    }
    first_traf = false;
    int64_t dts = (*decode_times)[index];
    bool relative = true;
    if (std::optional<Box> tfdt = Find(children, FourCC("tfdt"))) {
      Reader time(tfdt->payload, tfdt->payload_size);
      int version = time.U8();
      time.Skip(3);
      uint64_t decode_time = version == 1 ? time.U64() : time.U32();
      if (time.ok()) {
        dts = static_cast<int64_t>(std::min<uint64_t>(decode_time, kMaxTicks));
        relative = false;
      }
    }
    summary->relative = summary->relative || relative;
    const size_t first_sample = track.samples.size();
    uint64_t position = base;
    for (const Box& trun : children) {
      if (trun.type != FourCC("trun")) {
        continue;
      }
      Reader run(trun.payload, trun.payload_size);
      run.Skip(1);
      auto run_flags = static_cast<uint32_t>(run.Bits(3));
      size_t count = run.U32();
      if (run_flags & kTrunDataOffset) {
        position = base + static_cast<uint64_t>(static_cast<int64_t>(
                              static_cast<int32_t>(run.U32())));
      }
      uint32_t first_flags = run_flags & kTrunFirstSampleFlags ? run.U32() : 0;
      if (!run.ok()) {
        break;
      }
      const size_t entry =
          size_t{4} *
          (((run_flags & kTrunDuration) != 0) + ((run_flags & kTrunSize) != 0) +
           ((run_flags & kTrunFlags) != 0) +
           ((run_flags & kTrunCompositionOffset) != 0));
      if (entry > 0) {
        count = std::min(count, run.remaining() / entry);
      } else {
        count = std::min(count, kMaxDefaultSamples);
        if (default_size > 0 && io.file_size > 0) {
          count = std::min<size_t>(
              count, static_cast<uint64_t>(io.file_size) / default_size);
        }
      }
      if (count > budget) {
        LOGW("moof at %lld: more than %zu samples; the rest skipped",
             static_cast<long long>(offset), kMaxFragmentSamples);
        count = budget;
      }
      budget -= count;
      if (store && (run_flags & kTrunCompositionOffset)) {
        Reader offsets = run;
        const size_t before = entry - 4;
        for (size_t i = 0; i < count && offsets.ok(); ++i) {
          offsets.Skip(before);
          track.dts_shift = std::max<int64_t>(
              track.dts_shift, -int64_t{static_cast<int32_t>(offsets.U32())});
        }
      }
      for (size_t i = 0; i < count; ++i) {
        uint32_t duration =
            run_flags & kTrunDuration ? run.U32() : default_duration;
        uint32_t sample_size = run_flags & kTrunSize ? run.U32() : default_size;
        uint32_t sample_flags =
            run_flags & kTrunFlags ? run.U32() : default_flags;
        if (i == 0 && (run_flags & kTrunFirstSampleFlags)) {
          sample_flags = first_flags;
        }
        int64_t composition = run_flags & kTrunCompositionOffset
                                  ? static_cast<int32_t>(run.U32())
                                  : 0;
        if (!run.ok()) {
          break;
        }
        const bool sync = track.type != MediaType::kVideo ||
                          !(sample_flags & kSampleIsNonSync);
        Sample sample = MakeSample(track, position, sample_size, sync, dts,
                                   composition, duration);
        summary->samples++;
        if (summary->start == kNoTimestamp || sample.dts < summary->start) {
          summary->start = sample.dts;
        }
        const int64_t sample_end =
            Rescale(dts + composition + duration - track.media_time,
                    track.timescale) +
            track.empty;
        summary->end = std::max(summary->end, sample_end);
        if (sync && index == static_cast<size_t>(seek_track_) &&
            summary->sync_time == kNoTimestamp) {
          summary->sync_time = sample.pts();
        }
        if (store && track.enabled) {
          track.samples.push_back(sample);
        }
        position += sample_size;
        dts = ClampTicks(dts + duration);
      }
    }
    if (store && track.enabled &&
        !ParseSubsamples(traf.payload, traf.payload_size, &track,
                         first_sample)) {
      *io.error = "invalid TTML subsample table";
      return false;
    }
    previous_end = position;
    (*decode_times)[index] = dts;
  }
  return true;
}

LoadResult FragmentState::LoadNextFragment(const IoContext& io,
                                           std::vector<Track>* tracks) {
  for (Track& track : *tracks) {
    const size_t consumed = track.enabled ? track.next : track.samples.size();
    for (size_t i = 0; i < consumed; ++i) {
      const uint64_t offset = track.samples[i].offset;
      if (!track.moov_subsamples.contains(offset))
        track.subsamples.erase(offset);
    }
    if (track.enabled) {
      track.samples.erase(
          track.samples.begin(),
          track.samples.begin() + static_cast<ptrdiff_t>(track.next));
    } else {
      track.samples.clear();
    }
    track.next = 0;
  }
  for (;;) {
    if (io.Stopped()) {
      return LoadResult::kAborted;
    }
    uint32_t type;
    uint64_t size;
    uint64_t header;
    const int64_t offset = next_fragment_offset_;
    LoadResult result = ReadBoxHeader(io, offset, &type, &size, &header);
    if (result != LoadResult::kLoaded || type == FourCC("mfra")) {
      if (result != LoadResult::kAborted && result != LoadResult::kError) {
        fragments_ended_ = true;
        return LoadResult::kEnd;
      }
      return result;
    }
    next_fragment_offset_ = offset + static_cast<int64_t>(size);
    if (type != FourCC("moof")) {
      continue;
    }
    std::vector<uint8_t> moof;
    result = ReadMoof(io, offset, size, &moof);
    if (result == LoadResult::kEnd) {
      *io.error = TagError(
          ErrorKind::kEndedEarly,
          "input ended in a moof box (truncated file or lost connection)");
      return LoadResult::kError;
    }
    if (result != LoadResult::kLoaded) {
      return result;
    }
    std::vector<int64_t> decode_times;
    decode_times.reserve(tracks->size());
    for (const Track& track : *tracks) {
      decode_times.push_back(track.decode_time);
    }
    MoofSummary summary;
    if (!ParseMoof(io, moof.data(), moof.size(), offset, true, tracks,
                   &decode_times, &summary)) {
      return LoadResult::kError;
    }
    for (size_t i = 0; i < tracks->size(); ++i) {
      (*tracks)[i].decode_time = decode_times[i];
    }
    last_fragment_start_ = summary.start;
    return LoadResult::kLoaded;
  }
}

LoadResult FragmentState::Fill(const IoContext& io,
                               std::vector<Track>* tracks) {
  for (;;) {
    int64_t candidate = kInfiniteTime;
    bool starving = false;
    size_t unread = 0;
    for (Track& track : *tracks) {
      if (!track.enabled) {
        continue;
      }
      while (track.skip_before != kNoTimestamp &&
             track.next < track.samples.size()) {
        const Sample& sample = track.samples[track.next];
        if (sample.dts + sample.duration > track.skip_before &&
            (sample.sync || track.type != MediaType::kVideo)) {
          track.skip_before = kNoTimestamp;
          break;
        }
        track.next++;
      }
      if (track.next < track.samples.size()) {
        candidate = std::min(candidate, track.samples[track.next].dts);
        unread += track.samples.size() - track.next;
      } else {
        starving = true;
      }
    }
    if (!starving || fragments_ended_ || unread >= kMaxFragmentSamples ||
        (candidate != kInfiniteTime && last_fragment_start_ != kNoTimestamp &&
         last_fragment_start_ > candidate)) {
      return LoadResult::kLoaded;
    }
    LoadResult result = LoadNextFragment(io, tracks);
    if (result == LoadResult::kError || result == LoadResult::kAborted) {
      return result;
    }
  }
}

LoadResult FragmentState::StartAt(const IoContext& io,
                                  std::vector<Track>* tracks,
                                  int64_t offset,
                                  int64_t time) {
  fragments_ended_ = false;
  last_fragment_start_ = kNoTimestamp;
  std::vector<int64_t> decode_times = DecodeTimesAt(*tracks, time);
  for (size_t i = 0; i < tracks->size(); ++i) {
    Track& track = (*tracks)[i];
    track.samples.clear();
    track.subsamples = track.moov_subsamples;
    track.next = 0;
    track.skip_before = kNoTimestamp;
    track.decode_time = decode_times[i];
    if (offset == kMoovSamples) {
      if (track.enabled) {
        track.samples = track.moov_samples;
      }
      track.decode_time = track.moov_decode_time;
    }
  }
  if (offset == kMoovSamples) {
    next_fragment_offset_ = first_fragment_offset_;
    return LoadResult::kLoaded;
  }
  next_fragment_offset_ = offset;
  return LoadNextFragment(io, tracks);
}

std::vector<int64_t> FragmentState::DecodeTimesAt(
    const std::vector<Track>& tracks,
    int64_t time) const {
  std::vector<int64_t> decode_times;
  decode_times.reserve(tracks.size());
  for (const Track& track : tracks) {
    decode_times.push_back(ClampTicks(
        ToTicks(time - track.empty, track.timescale) + track.media_time));
  }
  return decode_times;
}

LoadResult FragmentState::Scan(const IoContext& io,
                               std::vector<Track>* tracks,
                               int64_t* offset,
                               std::vector<int64_t>* decode_times,
                               int64_t until,
                               bool add_points) {
  for (;;) {
    if (io.Stopped()) {
      return LoadResult::kAborted;
    }
    uint32_t type;
    uint64_t size;
    uint64_t header;
    const int64_t box_offset = *offset;
    LoadResult result = ReadBoxHeader(io, box_offset, &type, &size, &header);
    if (result != LoadResult::kLoaded || type == FourCC("mfra")) {
      return result == LoadResult::kLoaded ? LoadResult::kEnd : result;
    }
    *offset = box_offset + static_cast<int64_t>(size);
    if (type != FourCC("moof")) {
      continue;
    }
    std::vector<uint8_t> moof;
    result = ReadMoof(io, box_offset, size, &moof);
    if (result != LoadResult::kLoaded) {
      return result;
    }
    MoofSummary summary;
    ParseMoof(io, moof.data(), moof.size(), box_offset, false, tracks,
              decode_times, &summary);
    fragment_end_ = std::max(fragment_end_, summary.end);
    scanned_samples_ += summary.samples;
    if (scanned_samples_ > kMaxSamples) {
      LOGW("more than %zu samples in the fragments; the rest not indexed",
           kMaxSamples);
      return LoadResult::kEnd;
    }
    if (add_points && summary.sync_time != kNoTimestamp) {
      SeekPoint point = {summary.sync_time, box_offset};
      auto at = std::upper_bound(
          seek_points_.begin(), seek_points_.end(), point.time,
          [](int64_t t, const SeekPoint& p) { return t < p.time; });
      seek_points_.insert(at, point);
      if (point.time > until) {
        return LoadResult::kLoaded;
      }
    }
  }
}

LoadResult FragmentState::ScanIndex(const IoContext& io,
                                    std::vector<Track>* tracks,
                                    int64_t time) {
  if (index_complete_ ||
      (!seek_points_.empty() &&
       seek_points_.back().offset >= first_fragment_offset_ &&
       seek_points_.back().time > time)) {
    return LoadResult::kLoaded;
  }
  LoadResult result =
      Scan(io, tracks, &scan_offset_, &scan_decode_times_, time, true);
  if (result == LoadResult::kEnd) {
    index_complete_ = true;
    return LoadResult::kLoaded;
  }
  return result;
}

bool FragmentState::Seek(const IoContext& io,
                         std::vector<Track>* tracks,
                         int64_t time) {
  if (io.file_size > 0) {
    LoadResult result = ScanIndex(io, tracks, time);
    if (result != LoadResult::kLoaded) {
      LOGW("seek to %.3f s: %s", time / 1e6,
           result == LoadResult::kAborted ? "interrupted" : io.error->c_str());
      return false;
    }
  }
  size_t point = static_cast<size_t>(
      std::upper_bound(
          seek_points_.begin(), seek_points_.end(), time,
          [](int64_t t, const SeekPoint& p) { return t < p.time; }) -
      seek_points_.begin());
  point = point > 0 ? point - 1 : 0;
  Track& seek_track = (*tracks)[seek_track_];
  size_t keyframe;
  for (;;) {
    LoadResult result = seek_points_.empty()
                            ? StartAt(io, tracks, first_fragment_offset_, 0)
                            : StartAt(io, tracks, seek_points_[point].offset,
                                      seek_points_[point].time);
    if (result == LoadResult::kError || result == LoadResult::kAborted) {
      LOGW("seek to %.3f s: %s", time / 1e6,
           result == LoadResult::kAborted ? "interrupted" : io.error->c_str());
      return false;
    }
    const std::vector<Sample>& samples = seek_track.samples;
    keyframe = samples.size();
    for (size_t j = 0; j < samples.size(); ++j) {
      if (!samples[j].sync) {
        continue;
      }
      if (samples[j].pts() <= time || keyframe == samples.size()) {
        keyframe = j;
      }
      if (samples[j].pts() > time) {
        break;
      }
    }
    const bool before =
        keyframe < samples.size() && samples[keyframe].pts() <= time;
    if (before || point == 0 || !seek_track.enabled) {
      break;
    }
    --point;
  }
  int64_t target = time;
  if (keyframe < seek_track.samples.size()) {
    seek_track.next = keyframe;
    target = seek_track.samples[keyframe].pts();
  } else {
    seek_track.skip_before = time;
  }
  for (size_t i = 0; i < tracks->size(); ++i) {
    if (i != static_cast<size_t>(seek_track_)) {
      (*tracks)[i].skip_before = target;
    }
  }
  return true;
}

}  // namespace mp4

}  // namespace lychee
