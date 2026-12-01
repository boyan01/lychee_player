#define LOG_TAG "mpegts"

#include "backends/demuxers/mp2t/ts_reader.h"

#include <algorithm>
#include <cstdlib>

#include "base/log.h"
#include "media/util/elementary_stream.h"

namespace lychee {

namespace {

// Packets read at a time: 96 KB.
constexpr int64_t kChunkPackets = 512;
// Bytes looked at for the first sync byte.
constexpr int64_t kSyncBytes = int64_t{64} * 1024;
constexpr int64_t kWrapTicks = int64_t{1} << 33;
// A larger distance to the next packet is a gap, not a duration.
constexpr int64_t kMaxPacketDuration = 10 * kMicrosPerSecond;
// A stream's DTS going back by more than this starts a new run.
constexpr int64_t kMaxStepBack = kMicrosPerSecond / 2;
// Packets of other streams held back for the anchor's first frame in a
// run found while reading, at most: muxers interleave streams closer.
constexpr int64_t kMaxHold = 2 * kMicrosPerSecond;
// And in bytes, for packets whose timestamps do not move on: 2 s of
// audio, or of subtitles, is far less.
constexpr size_t kMaxHoldBytes = size_t{4} << 20;
// ADTS frames are at most 8191 bytes, MP3 frames less; more without one
// is not either.
constexpr size_t kMaxAdtsBuffer = size_t{64} * 1024;
// Match the PES parser's byte limit; also bound metadata for tiny PES packets.
constexpr size_t kMaxVideoBuffer = size_t{32} << 20;
constexpr size_t kMaxVideoMarks = 4096;

// Where 2-3 sync bytes |stride| apart start in |data|, or -1.
int64_t FindSync(const uint8_t* data, size_t size, int stride) {
  const size_t prefix = static_cast<size_t>(stride) - kTsPacketSize;
  const size_t count = std::min<size_t>(3, size / static_cast<size_t>(stride));
  if (count < 2) {
    return -1;
  }
  for (size_t i = 0; i < static_cast<size_t>(stride); ++i) {
    bool match = true;
    for (size_t k = 0; k < count && match; ++k) {
      const size_t at = i + prefix + k * static_cast<size_t>(stride);
      match = at < size && data[at] == 0x47;
    }
    if (match) {
      return static_cast<int64_t>(i);
    }
  }
  return -1;
}

void Describe(int stream_type, const TsStreamEntry& entry, StreamInfo* info) {
  info->type = MediaType::kUnknown;
  VideoCodec video = VideoCodec::kUnknown;
  AudioCodec audio = AudioCodec::kUnknown;
  switch (stream_type) {
    case 0x1b:
      video = VideoCodec::kH264;
      break;
    case 0x24:
      video = VideoCodec::kHEVC;
      break;
    case 0x0f:
      audio = AudioCodec::kAAC;  // ADTS
      break;
    case 0x03:
    case 0x04:
      audio = AudioCodec::kMP3;
      break;
    case 0x81:
      audio = AudioCodec::kAC3;
      break;
    case 0x87:
      audio = AudioCodec::kEAC3;
      break;
    case 0x06:
      audio = entry.eac3  ? AudioCodec::kEAC3
              : entry.ac3 ? AudioCodec::kAC3
                          : AudioCodec::kUnknown;
      break;
    case 0x90:
      // Blu-ray's PGS (M2TS): a segment, or a display set, per PES packet.
      info->type = MediaType::kSubtitle;
      info->subtitle.codec_name = "hdmv_pgs_subtitle";
      break;
    default:
      break;
  }
  if (video != VideoCodec::kUnknown) {
    info->type = MediaType::kVideo;
    info->video.codec = video;
    info->video.codec_name = VideoCodecName(video);
  } else if (audio != AudioCodec::kUnknown) {
    info->type = MediaType::kAudio;
    info->audio.codec = audio;
    info->audio.codec_name = AudioCodecName(audio);
  }
  info->language = entry.language;
  if (entry.audio_type == 2) {
    info->role = TrackRole::kHearingImpaired;
  } else if (entry.audio_type == 3) {
    info->role = TrackRole::kDescription;
  }
}

// Whether a stream Describe() leaves out carries audio, video or
// subtitles (MPEG-2 video, DVB subtitles, DTS, ...) rather than data:
// PSI sections, DSM-CC, ID3 metadata, SCTE-35 cues.
bool IsOtherMedia(const TsStreamEntry& entry) {
  switch (entry.stream_type) {
    case 0x05:
    case 0x0a:
    case 0x0b:
    case 0x0c:
    case 0x0d:
    case 0x13:
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17:
    case 0x18:
    case 0x19:
    case 0x1a:
    case 0x7f:
    case 0x86:
      return false;
    case 0x06:
      return entry.other_media;
    default:
      return true;
  }
}

}  // namespace

TsReader::TsReader(DataSource* source) : source_(source), parser_(this) {}
TsReader::~TsReader() = default;

// static
bool TsReader::Detect(const uint8_t* data, size_t size) {
  return FindSync(data, size, kTsPacketSize) == 0 ||
         FindSync(data, size, kTsPacketSize + 4) == 0;
}

// static
int64_t TsReader::Nearest(int64_t ticks, int64_t reference) {
  int64_t delta = (ticks - reference) % kWrapTicks;
  if (delta < 0) {
    delta += kWrapTicks;
  }
  if (delta >= kWrapTicks / 2) {
    delta -= kWrapTicks;
  }
  return reference + delta;
}

void TsReader::SetRange(int64_t begin, int64_t end) {
  begin_ = begin;
  end_ = end;
  buffer_offset_ = read_position_ = begin;
}

bool TsReader::Sync(std::string* error) {
  int64_t want = kSyncBytes;
  if (end_ >= 0) {
    want = std::min(want, end_ - begin_);
  }
  buffer_.resize(static_cast<size_t>(std::max<int64_t>(want, 0)));
  size_t filled = 0;
  while (filled < buffer_.size()) {
    int64_t n = source_->Read(begin_ + static_cast<int64_t>(filled),
                              buffer_.data() + filled, buffer_.size() - filled);
    if (n < 0) {
      *error = source_->error();
      buffer_.clear();
      return false;
    }
    if (n == 0) {
      break;
    }
    filled += static_cast<size_t>(n);
  }
  buffer_.resize(filled);
  for (int stride :
       {static_cast<int>(kTsPacketSize), static_cast<int>(kTsPacketSize) + 4}) {
    int64_t at = FindSync(buffer_.data(), buffer_.size(), stride);
    if (at >= 0) {
      packet_size_ = stride;
      data_start_ = begin_ + at;
      buffer_.erase(buffer_.begin(), buffer_.begin() + at);
      buffer_offset_ = data_start_;
      read_position_ = begin_ + static_cast<int64_t>(filled);
      if (filled < static_cast<size_t>(want)) {
        eof_ = true;
      }
      return true;
    }
  }
  buffer_.clear();
  *error = "not an MPEG-TS stream (no sync bytes)";
  return false;
}

bool TsReader::ReadMore() {
  if (data_start_ < 0) {
    if (!Sync(&error_)) {
      return false;
    }
  } else {
    int64_t want = packet_size_ * kChunkPackets;
    if (end_ >= 0) {
      want = std::min(want, end_ - read_position_);
    }
    if (want <= 0) {
      eof_ = true;
    } else {
      const size_t old = buffer_.size();
      buffer_.resize(old + static_cast<size_t>(want));
      int64_t n = source_->Read(read_position_, buffer_.data() + old,
                                static_cast<size_t>(want));
      if (n < 0) {
        buffer_.resize(old);
        error_ = source_->error();
        return false;
      }
      buffer_.resize(old + static_cast<size_t>(n));
      read_position_ += n;
      eof_ = n == 0;
    }
  }

  const size_t size = static_cast<size_t>(packet_size_);
  const size_t prefix = size - kTsPacketSize;
  size_t p = 0;
  while (p + size <= buffer_.size()) {
    if (buffer_[p + prefix] != 0x47) {
      // Lost sync: the next place with two sync bytes a packet apart.
      size_t q = p + 1;
      bool found = false;
      for (; q + size + prefix < buffer_.size(); ++q) {
        if (buffer_[q + prefix] == 0x47 && buffer_[q + size + prefix] == 0x47) {
          found = true;
          break;
        }
      }
      if (synced_) {
        LOGW("lost sync at byte %lld",
             static_cast<long long>(buffer_offset_ + p));
        synced_ = false;
      }
      p = found || !eof_ ? q : buffer_.size();
      if (!found) {
        break;
      }
    }
    synced_ = true;
    parser_.Parse(buffer_.data() + p + prefix,
                  buffer_offset_ + static_cast<int64_t>(p));
    p += size;
  }
  if (eof_) {
    p = buffer_.size();
  }
  buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<ptrdiff_t>(p));
  buffer_offset_ += static_cast<int64_t>(p);
  if (eof_ && !flushed_) {
    Flush();
  }
  return true;
}

void TsReader::Flush() {
  flushed_ = true;
  parser_.Flush();
  for (size_t i = 0; i < states_.size(); ++i) {
    if (!states_[i].held.empty()) {
      (*timeline_)[states_[i].run].anchored = true;
      Release(static_cast<int>(i));
    }
  }
  for (size_t i = 0; i < states_.size(); ++i) {
    ScanVideo(static_cast<int>(i), true);
  }
  for (StreamState& state : states_) {
    state.adts.clear();
    if (state.pending.valid) {
      state.pending.valid = false;
      if (state.pending.packet.duration <= 0) {
        state.pending.packet.duration = state.last_duration;
      }
      queue_.push_back({std::move(state.pending.packet), state.pending.offset});
    }
  }
}

bool TsReader::Probe(int64_t max_bytes, std::string* error) {
  for (;;) {
    bool done = parser_.has_program() && !streams_.empty();
    for (const TsStream& stream : streams_) {
      // A subtitle's first picture may come minutes in.
      done &= stream.info.type == MediaType::kSubtitle ||
              (stream.configured && stream.first_pts != kNoTimestamp);
    }
    if (done || eof_ || read_position_ - begin_ >= max_bytes) {
      break;
    }
    if (!ReadMore()) {
      *error = error_;
      return false;
    }
  }
  if (!parser_.has_program()) {
    *error = "no MPEG-TS program";
    return false;
  }
  return true;
}

DemuxerReadResult TsReader::Read(EncodedPacket* packet, int64_t* offset) {
  while (queue_.empty()) {
    if (eof_ && flushed_) {
      return DemuxerReadResult::kEndOfStream;
    }
    if (!ReadMore()) {
      return DemuxerReadResult::kError;
    }
  }
  *packet = std::move(queue_.front().packet);
  *offset = queue_.front().offset;
  queue_.pop_front();
  return DemuxerReadResult::kOk;
}

void TsReader::Restart(int64_t offset, int64_t reference) {
  parser_.Reset();
  queue_.clear();
  for (StreamState& state : states_) {
    state.pending.valid = false;
    state.video = VideoAssembly();
    state.adts.clear();
    state.adts_anchor = kNoTimestamp;
    state.run = -1;
    state.last_ticks = kNoTimestamp;
    state.run_end = kNoTimestamp;
    state.left_end = kNoTimestamp;
    state.held.clear();
    state.held_bytes = 0;
    state.end = kNoTimestamp;
    state.overlap_until = kNoTimestamp;
  }
  buffer_.clear();
  if (data_start_ >= 0) {
    offset = std::max(offset, data_start_);
    offset = data_start_ + (offset - data_start_) / packet_size_ * packet_size_;
  } else {
    begin_ = offset;
  }
  buffer_offset_ = read_position_ = offset;
  eof_ = false;
  flushed_ = false;
  synced_ = true;
  reference_ =
      reference == kNoTimestamp ? kNoTimestamp : MicrosToTicks(reference);
  last_ticks_ = kNoTimestamp;
  placed_run_ = -1;
}

int64_t TsReader::Unwrap(int64_t ticks) {
  const int64_t reference =
      last_ticks_ != kNoTimestamp ? last_ticks_ : reference_;
  last_ticks_ = reference == kNoTimestamp ? ticks : Nearest(ticks, reference);
  return last_ticks_;
}

void TsReader::AdoptProgram(const TsReader& other) {
  parser_.AdoptProgram(other.parser_);
  streams_ = other.streams_;
  stream_by_pid_ = other.stream_by_pid_;
  states_.assign(streams_.size(), StreamState());
}

// static
size_t TsReader::RunAt(const TsTimeline& timeline, int64_t offset) {
  size_t run = 0;
  while (run + 1 < timeline.size() && timeline[run + 1].offset <= offset) {
    ++run;
  }
  return run;
}

void TsReader::Join(int index,
                    const PesPacket& pes,
                    int64_t* pts,
                    int64_t* dts) {
  const int64_t raw = pes.dts >= 0 ? pes.dts : pes.pts;
  if (raw < 0) {
    *pts = *dts = kNoTimestamp;
    return;
  }
  TsTimeline& timeline = *timeline_;
  StreamState& state = states_[index];
  // Subtitles come seconds or minutes apart, which would look like
  // timestamps starting over: they take the run where they are read.
  const bool sparse = streams_[index].info.type == MediaType::kSubtitle;
  int64_t ticks;
  if (state.run < 0 || sparse) {
    state.run = static_cast<int>(RunAt(timeline, pes.offset));
    TsRun& run = timeline[state.run];
    if (run.start == kNoTimestamp && !sparse) {
      run.start = TicksToMicros(raw);
    }
    ticks = Nearest(raw, reference_ != kNoTimestamp
                             ? reference_ - MicrosToTicks(run.shift)
                         : run.start != kNoTimestamp ? MicrosToTicks(run.start)
                                                     : raw);
  } else {
    ticks = Nearest(raw, state.last_ticks);
    const int64_t step = TicksToMicros(ticks - state.last_ticks);
    if (step < -kMaxStepBack || step > kMaxPacketDuration) {
      if (!state.held.empty()) {
        timeline[state.run].anchored = true;
        Release(index);
      }
      state.run = NextRun(state.run, pes.offset, raw);
      state.left_end = state.run_end;
      state.run_end = kNoTimestamp;
      ticks = Nearest(raw, MicrosToTicks(timeline[state.run].start));
      if (!IsAnchor(index)) {
        state.overlap_until = state.end;
      }
    }
  }
  state.last_ticks = ticks;
  TsRun& run = timeline[state.run];
  *dts = TicksToMicros(ticks) + run.shift;
  if (pes.pts < 0) {
    *pts = kNoTimestamp;
    return;
  }
  const int64_t pts_read = TicksToMicros(Nearest(pes.pts, ticks));
  if (!IsAnchor(index)) {
    *pts = pts_read + run.shift;
    return;
  }
  if (!run.anchored && state.run > 0) {
    // Found while reading, maybe by another stream: the anchor's first
    // frame follows the anchor's last one in the run before, as read up
    // to here if it was (the run's end may include later runs not found
    // yet).
    const int64_t previous_end = state.left_end != kNoTimestamp
                                     ? state.left_end
                                     : timeline[state.run - 1].end;
    if (previous_end != kNoTimestamp) {
      run.shift = previous_end - pts_read;
      *dts = TicksToMicros(ticks) + run.shift;
      LOGI("timestamps at byte %lld: %lld us on, placed by the video",
           static_cast<long long>(run.offset),
           static_cast<long long>(run.shift));
    }
    run.anchored = true;
    placed_run_ = state.run;
  }
  *pts = pts_read + run.shift;
  const int64_t end = *pts + state.last_duration;
  if (run.end == kNoTimestamp || end > run.end) {
    run.end = end;
  }
  if (state.run_end == kNoTimestamp || end > state.run_end) {
    state.run_end = end;
  }
}

bool TsReader::Holds(int index) const {
  const StreamState& state = states_[index];
  return timeline_ && state.run > 0 && !IsAnchor(index) &&
         !(*timeline_)[state.run].anchored;
}

void TsReader::Release(int index) {
  StreamState& state = states_[index];
  std::vector<Held> held = std::move(state.held);
  state.held.clear();
  state.held_bytes = 0;
  const int64_t shift = (*timeline_)[state.run].shift;
  for (Held& packet : held) {
    packet.pes.data = packet.data.data();
    Deliver(index, packet.pes,
            packet.pts != kNoTimestamp ? packet.pts + shift : kNoTimestamp,
            packet.dts != kNoTimestamp ? packet.dts + shift : kNoTimestamp);
  }
}

void TsReader::Skip(int stream_type) {
  if (std::find(skipped_.begin(), skipped_.end(), stream_type) ==
      skipped_.end()) {
    skipped_.push_back(stream_type);
  }
}

void TsReader::CheckLayer(int index, const PesPacket& pes) {
  StreamState& state = states_[index];
  if (state.layer_checks == 0 || pes.size < 2) {
    return;
  }
  --state.layer_checks;
  if (pes.data[0] != 0xff || (pes.data[1] & 0xe0) != 0xe0) {
    return;
  }
  state.layer_checks = 0;
  const int layer = (pes.data[1] >> 1) & 3;  // 1: Layer III, 0: reserved
  if (layer > 1) {
    LOGW("stream %d: MPEG audio Layer %s, not taken", index,
         layer == 3 ? "I" : "II");
    Skip(state.stream_type);
  }
}

bool TsReader::IsAnchor(int index) const {
  if (streams_[index].info.type == MediaType::kVideo) {
    return true;
  }
  return std::none_of(streams_.begin(), streams_.end(), [](const TsStream& s) {
    return s.info.type == MediaType::kVideo;
  });
}

int TsReader::NextRun(int run, int64_t offset, int64_t ticks) {
  TsTimeline& timeline = *timeline_;
  const size_t next = static_cast<size_t>(run) + 1;
  if (next < timeline.size()) {
    const int64_t start = MicrosToTicks(timeline[next].start);
    if (std::abs(TicksToMicros(Nearest(ticks, start) - start)) <=
        kMaxPacketDuration) {
      return static_cast<int>(next);
    }
  }
  // A reset not found before: go on from where the anchor got to in this
  // run, until its first frame in the new one sets the shift (other
  // streams wait for it). Runs after it keep theirs.
  TsRun added;
  added.offset = offset;
  added.start = TicksToMicros(ticks);
  added.anchored = false;
  const TsRun& current = timeline[run];
  int64_t end = kNoTimestamp;
  for (size_t i = 0; i < states_.size(); ++i) {
    const StreamState& state = states_[i];
    if (IsAnchor(static_cast<int>(i)) && state.run == run &&
        state.run_end != kNoTimestamp) {
      end = std::max(end == kNoTimestamp ? state.run_end : end, state.run_end);
    }
  }
  if (end == kNoTimestamp) {
    end = current.end != kNoTimestamp ? current.end
                                      : current.shift + current.start;
  }
  added.shift = end - added.start;
  LOGI("timestamps start over at byte %lld: %lld us on from %lld us",
       static_cast<long long>(offset), static_cast<long long>(added.shift),
       static_cast<long long>(added.start));
  timeline.insert(timeline.begin() + static_cast<ptrdiff_t>(next), added);
  for (StreamState& state : states_) {
    if (state.run >= static_cast<int>(next)) {
      ++state.run;
    }
  }
  return static_cast<int>(next);
}

void TsReader::OnProgram(const std::vector<TsStreamEntry>& entries) {
  std::map<int, int> by_pid;
  std::vector<bool> taken(streams_.size(), false);
  std::vector<const TsStreamEntry*> unmatched;
  for (const TsStreamEntry& entry : entries) {
    StreamInfo info;
    Describe(entry.stream_type, entry, &info);
    if (info.type == MediaType::kUnknown) {
      if (IsOtherMedia(entry)) {
        Skip(entry.stream_type);
      }
      continue;
    }
    auto same = stream_by_pid_.find(entry.pid);
    if (same != stream_by_pid_.end() &&
        streams_[same->second].info.type == info.type) {
      by_pid[entry.pid] = same->second;
      taken[same->second] = true;
      states_[same->second].stream_type = entry.stream_type;
    } else {
      unmatched.push_back(&entry);
    }
  }
  for (const TsStreamEntry* entry : unmatched) {
    StreamInfo info;
    Describe(entry->stream_type, *entry, &info);
    int index = -1;
    for (size_t i = 0; i < streams_.size(); ++i) {
      if (!taken[i] && streams_[i].info.type == info.type) {
        index = static_cast<int>(i);
        break;
      }
    }
    if (index < 0) {
      index = static_cast<int>(streams_.size());
      streams_.emplace_back();
      states_.emplace_back();
      taken.push_back(false);
      info.index = index;
      streams_[index].info = info;
    } else {
      LOGI("stream %d: PID %d -> %d", index, streams_[index].pid, entry->pid);
      StreamInfo& existing = streams_[index].info;
      existing.video.codec = info.video.codec;
      existing.video.codec_name = info.video.codec_name;
      existing.audio.codec = info.audio.codec;
      existing.audio.codec_name = info.audio.codec_name;
    }
    // A PID replacement starts a different elementary byte stream. Never
    // attach its first bytes to the previous PID's unfinished picture.
    states_[index].video = VideoAssembly();
    taken[index] = true;
    streams_[index].pid = entry->pid;
    by_pid[entry->pid] = index;
    states_[index].stream_type = entry->stream_type;
  }
  for (size_t i = 0; i < taken.size(); ++i) {
    if (!taken[i]) {
      states_[i].video = VideoAssembly();
    }
  }
  stream_by_pid_ = std::move(by_pid);
}

void TsReader::OnPes(const PesPacket& pes) {
  auto it = stream_by_pid_.find(pes.pid);
  if (it == stream_by_pid_.end()) {
    return;
  }
  const int index = it->second;
  int64_t pts;
  int64_t dts;
  if (!timeline_) {
    pts = pes.pts >= 0 ? TicksToMicros(Unwrap(pes.pts)) : kNoTimestamp;
    dts = pes.dts >= 0 ? TicksToMicros(Unwrap(pes.dts)) : pts;
    Deliver(index, pes, pts, dts);
    return;
  }
  Join(index, pes, &pts, &dts);
  if (Holds(index)) {
    // Kept until the anchor places the run, so that the packets go out
    // on its shift and not on one that would step back.
    StreamState& state = states_[index];
    TsRun& run = (*timeline_)[state.run];
    Held held;
    held.pes = pes;
    held.data.assign(pes.data, pes.data + pes.size);
    held.pts = pts != kNoTimestamp ? pts - run.shift : kNoTimestamp;
    held.dts = dts != kNoTimestamp ? dts - run.shift : kNoTimestamp;
    state.held_bytes += held.data.size();
    state.held.push_back(std::move(held));
    const int64_t first = state.held.front().dts;
    const int64_t last = state.held.back().dts;
    if ((first != kNoTimestamp && last != kNoTimestamp &&
         last - first > kMaxHold) ||
        state.held_bytes > kMaxHoldBytes) {
      // No anchor frame came: the run stays where it is.
      run.anchored = true;
      Release(index);
    }
    return;
  }
  Deliver(index, pes, pts, dts);
  if (placed_run_ >= 0) {
    const int placed = placed_run_;
    placed_run_ = -1;
    for (size_t i = 0; i < states_.size(); ++i) {
      if (states_[i].run == placed && !states_[i].held.empty()) {
        Release(static_cast<int>(i));
      }
    }
  }
}

void TsReader::Deliver(int index,
                       const PesPacket& pes,
                       int64_t pts,
                       int64_t dts) {
  if (streams_[index].info.type == MediaType::kVideo) {
    AssembleVideo(index, pes, pts, dts);
    return;
  }
  DeliverPacket(index, pes, pts, dts);
}

void TsReader::DeliverPacket(int index,
                             const PesPacket& pes,
                             int64_t pts,
                             int64_t dts) {
  TsStream& stream = streams_[index];

  if (stream.info.type == MediaType::kAudio &&
      (stream.info.audio.codec == AudioCodec::kAAC ||
       stream.info.audio.codec == AudioCodec::kMP3)) {
    if (stream.info.audio.codec == AudioCodec::kMP3) {
      CheckLayer(index, pes);
    }
    SplitFrames(index, pes, pts);
    return;
  }
  EncodedPacket packet;
  packet.stream_index = index;
  packet.pts = pts;
  packet.dts = dts;
  packet.keyframe = true;
  if (stream.info.type == MediaType::kVideo) {
    AccessUnitInfo au;
    const bool hevc = stream.info.video.codec == VideoCodec::kHEVC;
    ParseAccessUnit(pes.data, pes.size, hevc, &au);
    if (au.has_sps && !stream.configured) {
      VideoConfig& video = stream.info.video;
      video.width = au.width;
      video.height = au.height;
      video.sar_num = au.sar_num;
      video.sar_den = au.sar_den;
      video.color = au.color;
      stream.configured = true;
    }
    // Some encoders mark recovery points (open GOPs, intra refresh)
    // only with the random access indicator and fresh parameter sets.
    packet.keyframe = au.keyframe || (pes.random_access && au.has_sps);
  } else if (!stream.configured) {
    // AC-3 and E-AC-3 go to the decoder a PES packet at a time; the
    // first syncframe describes the stream.
    AdtsHeader header;
    if (stream.info.type == MediaType::kAudio &&
        ParseAc3Header(pes.data, pes.size, &header)) {
      stream.info.audio.sample_rate = header.sample_rate;
      stream.info.audio.channels = header.channels;
    }
    stream.configured = true;
  }
  if (pts == kNoTimestamp) {
    return;  // Cannot be scheduled.
  }
  packet.buffer = PacketBuffer::Copy(pes.data, pes.size);
  Emit(index, std::move(packet), pes.offset);
}

void TsReader::AssembleVideo(int index,
                             const PesPacket& pes,
                             int64_t pts,
                             int64_t dts) {
  VideoAssembly& video = states_[index].video;
  if (pes.size > kMaxVideoBuffer - video.data.size() ||
      video.marks.size() >= kMaxVideoMarks) {
    LOGW("stream %d: oversized video access unit dropped", index);
    video = VideoAssembly();
    if (pes.size > kMaxVideoBuffer) {
      return;
    }
  }
  video.marks.push_back(
      {video.data.size(), pts, dts, pes.offset, pes.random_access});
  video.data.insert(video.data.end(), pes.data, pes.data + pes.size);
  ScanVideo(index, false);
}

void TsReader::EmitVideo(int index, size_t end) {
  VideoAssembly& video = states_[index].video;
  if (!video.started || !video.has_slice) {
    return;
  }
  PesPacket packet;
  packet.data = video.data.data() + video.begin;
  packet.size = end - video.begin;
  packet.offset = video.current.offset;
  packet.random_access = video.current.random_access;
  DeliverPacket(index, packet, video.current.pts, video.current.dts);
}

void TsReader::ScanVideo(int index, bool flush) {
  VideoAssembly& video = states_[index].video;
  const bool hevc = streams_[index].info.video.codec == VideoCodec::kHEVC;
  const std::vector<uint8_t>& data = video.data;
  while (video.scan + 3 <= data.size()) {
    const size_t at = video.scan;
    size_t code = 0;
    if (data[at] == 0 && data[at + 1] == 0) {
      if (data[at + 2] == 1) {
        code = 3;
      } else if (at + 4 <= data.size() && data[at + 2] == 0 &&
                 data[at + 3] == 1) {
        code = 4;
      }
    }
    if (code == 0) {
      if (at + 3 == data.size() && data[at] == 0 && data[at + 1] == 0 &&
          data[at + 2] == 0) {
        break;  // A four-byte start code may finish in the next PES.
      }
      ++video.scan;
      continue;
    }
    const size_t header = at + code;
    // Enough to distinguish a first slice, even when its header crosses PES.
    const size_t needed = hevc ? 3 : 2;
    if (header + needed > data.size()) {
      break;
    }
    const int type = hevc ? (data[header] >> 1) & 0x3f : data[header] & 0x1f;
    const bool slice = hevc ? type < 32 : type == 1 || type == 2 || type == 5;
    // H.264 first_mb_in_slice == 0 has the one-bit ue(v) encoding '1'.
    // H.265 carries first_slice_segment_in_pic_flag after its NAL header.
    const bool first_slice = slice && (data[header + (hevc ? 2 : 1)] & 0x80);
    // ITU-T H.264 7.4.1.2.3 and H.265 7.4.2.4.4: these prefix NALs
    // following a picture belong to the next access unit, not that picture.
    const bool prefix =
        hevc ? (type >= 32 && type <= 35) || type == 39
             : (type >= 6 && type <= 9) || (type >= 14 && type <= 18);
    if (video.has_slice && (prefix || first_slice)) {
      EmitVideo(index, at);
      video.started = false;
      video.has_slice = false;
    }
    if (!video.started) {
      video.begin = at;
      video.current = VideoMark();
      // A PES timestamp describes the first access unit commencing there;
      // continuation PES timestamps must never retime the picture in progress.
      bool offset_found = false;
      while (!video.marks.empty() && video.marks.front().position <= header) {
        const VideoMark mark = video.marks.front();
        video.marks.pop_front();
        if (!offset_found || mark.position <= at) {
          video.current = mark;
          offset_found = true;
        }
      }
      video.started = true;
    }
    video.has_slice |= slice;
    video.scan = header + needed;
  }
  if (flush) {
    // No later start code at EOF: the last NAL ends with the input.
    EmitVideo(index, data.size());
    video = VideoAssembly();
    return;
  }
  // Retain the current access unit, and at least a possible split start code.
  const size_t consumed = video.started ? video.begin : video.scan;
  video.data.erase(video.data.begin(),
                   video.data.begin() + static_cast<ptrdiff_t>(consumed));
  video.scan -= consumed;
  video.begin = 0;
  for (VideoMark& mark : video.marks) {
    mark.position = mark.position > consumed ? mark.position - consumed : 0;
  }
}

void TsReader::SplitFrames(int index, const PesPacket& pes, int64_t pts) {
  TsStream& stream = streams_[index];
  StreamState& state = states_[index];
  auto* parse = stream.info.audio.codec == AudioCodec::kMP3 ? ParseMp3Header
                                                            : ParseAdtsHeader;
  const size_t boundary = state.adts.size();
  if (boundary == 0) {
    state.adts_offset = pes.offset;
  }
  state.adts.insert(state.adts.end(), pes.data, pes.data + pes.size);
  std::vector<uint8_t>& data = state.adts;
  bool anchored = false;
  size_t position = 0;
  while (position + 7 <= data.size()) {
    AdtsHeader header;
    if (!parse(&data[position], data.size() - position, &header)) {
      ++position;
      continue;
    }
    if (position + header.frame_length > data.size()) {
      break;
    }
    // The PES timestamp belongs to the first frame that starts in it.
    if (!anchored && position >= boundary && pts != kNoTimestamp) {
      state.adts_anchor = pts;
      state.adts_frames = 0;
      anchored = true;
    }
    if (state.adts_anchor != kNoTimestamp) {
      if (!stream.configured) {
        stream.info.audio.sample_rate = header.sample_rate;
        stream.info.audio.channels = header.channels;
        stream.configured = true;
      }
      // adts_frames counts samples since the anchor.
      const int64_t rate = header.sample_rate;
      const int64_t begin =
          state.adts_anchor + state.adts_frames * kMicrosPerSecond / rate;
      state.adts_frames += header.samples;
      const int64_t end =
          state.adts_anchor + state.adts_frames * kMicrosPerSecond / rate;
      EncodedPacket packet;
      packet.stream_index = index;
      packet.pts = packet.dts = begin;
      packet.duration = end - begin;
      packet.keyframe = true;
      packet.buffer = PacketBuffer::Copy(&data[position], header.frame_length);
      Emit(index, std::move(packet),
           position < boundary ? state.adts_offset : pes.offset);
    }
    position += header.frame_length;
  }
  data.erase(data.begin(), data.begin() + static_cast<ptrdiff_t>(position));
  if (data.size() > kMaxAdtsBuffer) {
    data.clear();
  }
  state.adts_offset = pes.offset;
}

void TsReader::Emit(int index, EncodedPacket packet, int64_t offset) {
  StreamState& state = states_[index];
  if (state.overlap_until != kNoTimestamp && packet.duration > 0) {
    // Where files were joined, audio usually ends after the video and
    // starts before it, so the next run's first frames overlap the end of
    // the run before. They are dropped (keeping at most half a frame of
    // overlap): the clock follows audio, and would go back.
    if (packet.pts + packet.duration / 2 < state.overlap_until) {
      return;
    }
    state.overlap_until = kNoTimestamp;
  }
  if (packet.pts != kNoTimestamp) {
    const int64_t end = packet.pts + std::max<int64_t>(packet.duration, 0);
    if (state.end == kNoTimestamp || end > state.end) {
      state.end = end;
    }
  }
  TsStream& stream = streams_[index];
  if (stream.first_pts == kNoTimestamp || packet.pts < stream.first_pts) {
    stream.first_pts = packet.pts;
  }
  if (state.pending.valid) {
    EncodedPacket& previous = state.pending.packet;
    const int64_t distance = packet.dts - previous.dts;
    if (distance > 0 && distance < kMaxPacketDuration) {
      state.last_duration = distance;
    }
    if (previous.duration <= 0) {
      previous.duration = distance > 0 && distance < kMaxPacketDuration
                              ? distance
                              : state.last_duration;
    }
    state.pending.valid = false;
    queue_.push_back({std::move(previous), state.pending.offset});
  }
  // A subtitle's next packet is not when it ends: the next display set
  // ends it.
  if (packet.duration > 0 || stream.info.type == MediaType::kSubtitle) {
    queue_.push_back({std::move(packet), offset});
    return;
  }
  state.pending.packet = std::move(packet);
  state.pending.offset = offset;
  state.pending.valid = true;
}

}  // namespace lychee
