#define LOG_TAG "segmented"

#include "backends/segmented/segment_reader.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

#include "base/crypto.h"
#include "base/log.h"

namespace lychee {

namespace {

// A segment's streams are known once each has a packet; this bounds the
// read when one never has.
constexpr int64_t kSegmentProbeBytes = 4 << 20;
// Segments read whole (encrypted, fMP4) are at most this large.
constexpr int64_t kMaxSegmentBytes = int64_t{256} << 20;
// What a source that connects on its first read downloads of the next segment
// ahead: a few seconds of HD and more.
constexpr size_t kPrefetchBytes = 16 << 20;

// A packet buffer that owns the vector it was written into.
class VectorPacketBuffer : public PacketBuffer {
 public:
  // |bytes| holds the data and kPacketPadding bytes after |size|.
  VectorPacketBuffer(std::vector<uint8_t> bytes, size_t size)
      : bytes_(std::move(bytes)) {
    data_ = bytes_.data();
    size_ = size;
  }

 private:
  std::vector<uint8_t> bytes_;
};

// |sample| as Annex B, written once into the packet's own buffer; null if
// a NAL length runs past its end.
std::shared_ptr<const PacketBuffer> ToAnnexB(const AnnexBConverter& converter,
                                             const PacketBuffer& sample,
                                             bool keyframe) {
  size_t reserve = sample.size() + kPacketPadding;
  if (keyframe) {
    for (const std::vector<uint8_t>& nal : converter.parameter_sets()) {
      reserve += nal.size() + 4;
    }
  }
  std::vector<uint8_t> bytes;
  bytes.reserve(reserve);
  if (!converter.Convert(sample.data(), sample.size(), keyframe, &bytes)) {
    return nullptr;
  }
  const size_t size = bytes.size();
  bytes.resize(size + kPacketPadding);
  return std::make_shared<VectorPacketBuffer>(std::move(bytes), size);
}

}  // namespace

// An fMP4 segment as Mp4Demuxer reads it: the map from memory, then the
// media from |source| (|length| bytes from |begin|, or to its end), kept
// in memory as it arrives. Its size is unknown, so Mp4Demuxer skips looking
// for a tail index before returning the first packet. |most_read| runs once
// three quarters of the media have arrived (or at EOF if length was unknown).
class SegmentStream : public DataSource {
 public:
  SegmentStream(std::shared_ptr<const std::vector<uint8_t>> map,
                DataSource* source,
                int64_t begin,
                int64_t length,
                std::function<void()> most_read)
      : map_(std::move(map)),
        source_(source),
        begin_(begin),
        length_(length),
        most_read_(std::move(most_read)) {}

  int64_t Read(int64_t offset, uint8_t* data, size_t size) override {
    const int64_t head = map_ ? static_cast<int64_t>(map_->size()) : 0;
    if (offset < 0 || size == 0) {
      return 0;
    }
    if (offset < head) {
      const size_t n = std::min(size, static_cast<size_t>(head - offset));
      memcpy(data, map_->data() + offset, n);
      return static_cast<int64_t>(n);
    }
    const int64_t at = offset - head;
    while (at >= bytes() && !ended_) {
      if (!Fill()) {
        return -1;
      }
    }
    if (at >= bytes()) {
      return 0;
    }
    const size_t n = std::min(size, static_cast<size_t>(bytes() - at));
    memcpy(data, media_.data() + at, n);
    return static_cast<int64_t>(n);
  }
  int64_t size() const override { return -1; }
  std::string url() const override { return source_->url(); }
  void Interrupt() override { source_->Interrupt(); }
  void ClearInterrupt() override { source_->ClearInterrupt(); }
  bool interrupted() const override { return source_->interrupted(); }
  std::string error() const override {
    return error_.empty() ? source_->error() : error_;
  }
  int64_t transfer_rate() const override { return source_->transfer_rate(); }

  int64_t bytes() const { return static_cast<int64_t>(media_.size()); }
  bool most_read() const {
    return ended_ || (total_ > 0 && bytes() >= total_ - total_ / 4);
  }

 private:
  bool Fill() {
    const int64_t limit =
        length_ >= 0 ? std::min(length_, kMaxSegmentBytes) : kMaxSegmentBytes;
    const size_t old = media_.size();
    if (static_cast<int64_t>(old) >= limit) {
      ended_ = true;
      if (length_ < 0 || length_ > kMaxSegmentBytes) {
        error_ = "segment too large";
        return false;
      }
      return true;
    }
    const size_t want = static_cast<size_t>(
        std::min<int64_t>(limit - static_cast<int64_t>(old), 256 << 10));
    media_.resize(old + want);
    const int64_t n = source_->Read(begin_ + static_cast<int64_t>(old),
                                    media_.data() + old, want);
    media_.resize(old + static_cast<size_t>(std::max<int64_t>(n, 0)));
    if (n < 0) {
      return false;
    }
    total_ = length_ >= 0 ? length_ : source_->size() - begin_;
    if (n == 0) {
      ended_ = true;
    } else if (old == 0 && total_ > 0) {
      media_.reserve(static_cast<size_t>(std::min(total_, limit)));
    }
    if (most_read_ && most_read()) {
      std::function<void()> most_read = std::move(most_read_);
      most_read_ = nullptr;
      most_read();
    }
    return true;
  }

  const std::shared_ptr<const std::vector<uint8_t>> map_;
  DataSource* const source_;
  const int64_t begin_;
  const int64_t length_;
  std::function<void()> most_read_;
  int64_t total_ = -1;
  std::vector<uint8_t> media_;
  bool ended_ = false;
  std::string error_;
};

void SegmentTransport::Track(DataSource* source) {
  std::lock_guard<std::mutex> lock(mutex_);
  active_ = source;
  if (source && (aborted_ || interrupted_)) {
    source->Interrupt();
  }
}

void SegmentTransport::Untrack(DataSource* source) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (active_ == source) {
    active_ = nullptr;
  }
}

void SegmentTransport::SetActiveMp4(Mp4Demuxer* mp4) {
  std::lock_guard<std::mutex> lock(mutex_);
  active_mp4_ = mp4;
}

bool SegmentTransport::Failed() {
  if (aborted_ || interrupted_) {
    return true;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  return active_ && active_->interrupted();
}

void SegmentTransport::Interrupt() {
  std::lock_guard<std::mutex> lock(mutex_);
  interrupted_ = true;
  if (active_mp4_) {
    active_mp4_->Interrupt();
  } else if (active_) {
    active_->Interrupt();
  }
  wake_.notify_all();
}

void SegmentTransport::Abort() {
  aborted_ = true;
  std::lock_guard<std::mutex> lock(mutex_);
  if (active_mp4_) {
    active_mp4_->Abort();
  } else if (active_) {
    active_->Interrupt();
  }
  wake_.notify_all();
}

void SegmentTransport::ClearInterrupt(const std::function<void()>& after) {
  std::lock_guard<std::mutex> lock(mutex_);
  interrupted_ = false;
  if (aborted_) {
    return;
  }
  if (after) {
    after();
  }
}

void SegmentTransport::WaitFor(int64_t wait_micros) {
  std::unique_lock<std::mutex> lock(mutex_);
  wake_.wait_for(lock, std::chrono::microseconds(std::max<int64_t>(wait_micros, 0)),
                 [this] { return aborted_ || interrupted_; });
}

bool SegmentTransport::ReadSource(std::unique_ptr<DataSource> source,
                                  const std::string& url,
                                  int64_t max_bytes,
                                  const char* what,
                                  std::string* data,
                                  std::string* final_url,
                                  std::string* error) {
  Track(source.get());
  data->clear();
  uint8_t chunk[16384];
  bool ok = true;
  for (;;) {
    const int64_t n =
        source->Read(static_cast<int64_t>(data->size()), chunk, sizeof(chunk));
    if (n < 0) {
      *error = url + ": " + source->error();
      ok = false;
      break;
    }
    if (n == 0) {
      break;
    }
    data->append(reinterpret_cast<const char*>(chunk), static_cast<size_t>(n));
    if (static_cast<int64_t>(data->size()) > max_bytes) {
      *error = url + ": " + what + " too large";
      ok = false;
      break;
    }
  }
  if (final_url) {
    *final_url = source->url().empty() ? url : source->url();
  }
  Track(nullptr);
  return ok;
}

bool SegmentTransport::FetchBytes(const std::string& url,
                                  int64_t offset,
                                  int64_t length,
                                  int64_t max_bytes,
                                  const char* what,
                                  std::string* data,
                                  std::string* final_url,
                                  std::string* error) {
  if (length < 0 && offset <= 0) {
    std::unique_ptr<DataSource> source = opener_(url, error);
    if (!source) {
      return false;
    }
    return ReadSource(std::move(source), url, max_bytes, what, data, final_url,
                      error);
  }
  std::unique_ptr<DataSource> source = opener_(url, error);
  if (!source) {
    return false;
  }
  Track(source.get());
  data->clear();
  const int64_t begin = std::max<int64_t>(offset, 0);
  const int64_t limit =
      length >= 0 ? std::min(length, max_bytes) : max_bytes + 1;
  uint8_t chunk[16384];
  bool ok = true;
  while (static_cast<int64_t>(data->size()) < limit) {
    const size_t want = static_cast<size_t>(std::min<int64_t>(
        sizeof(chunk), limit - static_cast<int64_t>(data->size())));
    const int64_t n =
        source->Read(begin + static_cast<int64_t>(data->size()), chunk, want);
    if (n < 0) {
      *error = url + ": " + source->error();
      ok = false;
      break;
    }
    if (n == 0) {
      break;
    }
    data->append(reinterpret_cast<const char*>(chunk), static_cast<size_t>(n));
  }
  if (ok && length < 0 && static_cast<int64_t>(data->size()) > max_bytes) {
    *error = url + ": " + what + " too large";
    ok = false;
  }
  if (ok && length >= 0 && static_cast<int64_t>(data->size()) < length) {
    *error = url + ": byte range past the end";
    ok = false;
  }
  if (ok && length < 0 && final_url) {
    *final_url = source->url().empty() ? url : source->url();
  }
  Track(nullptr);
  return ok;
}

bool SegmentTransport::FetchSegmentBytes(const std::string& url,
                                         int64_t offset,
                                         int64_t length,
                                         std::vector<uint8_t>* data,
                                         std::string* error,
                                         int64_t* rate,
                                         std::unique_ptr<DataSource> source) {
  if (!source) {
    source = opener_(url, error);
    if (!source) {
      return false;
    }
  }
  Track(source.get());
  const int64_t begin = std::max<int64_t>(offset, 0);
  const int64_t limit =
      length >= 0 ? std::min(length, kMaxSegmentBytes) : kMaxSegmentBytes;
  const size_t base = data->size();
  int64_t total = limit;
  if (length >= 0) {
    data->reserve(base + static_cast<size_t>(total));
  }
  int64_t got = 0;
  bool ok = true;
  while (got < total) {
    const size_t old = data->size();
    const size_t want =
        static_cast<size_t>(std::min<int64_t>(total - got, 256 << 10));
    data->resize(old + want);
    const int64_t n = source->Read(begin + got, data->data() + old, want);
    data->resize(old + static_cast<size_t>(std::max<int64_t>(n, 0)));
    if (n < 0) {
      *error = url + ": " + source->error();
      ok = false;
      break;
    }
    if (n == 0) {
      break;
    }
    if (got == 0 && length < 0 && source->size() > begin) {
      total = std::min(source->size() - begin, limit);
      data->reserve(base + static_cast<size_t>(total));
    }
    got += n;
  }
  if (ok && length < 0 && got >= limit) {
    *error = url + ": segment too large";
    ok = false;
  }
  if (ok && length >= 0 && got < length) {
    *error = url + ": byte range past the end";
    ok = false;
  }
  if (rate) {
    *rate = source->transfer_rate();
  }
  Track(nullptr);
  return ok;
}

bool SegmentTransport::Decrypt(const SegmentKey& key,
                               int64_t sequence,
                               std::vector<uint8_t>* data,
                               size_t from,
                               std::string* error) {
  auto known = keys_.find(key.url);
  if (known == keys_.end()) {
    std::vector<uint8_t> bytes;
    if (!FetchSegmentBytes(key.url, -1, -1, &bytes, error)) {
      return false;
    }
    if (bytes.size() != 16) {
      *error = key.url + ": an AES-128 key is 16 bytes, not " +
               std::to_string(bytes.size());
      return false;
    }
    std::array<uint8_t, 16> value{};
    std::copy(bytes.begin(), bytes.end(), value.begin());
    known = keys_.emplace(key.url, value).first;
  }
  uint8_t iv[16];
  SegmentIv(key, sequence, iv);
  return DecryptAes128CbcPkcs7(known->second.data(), iv, data, from, error);
}

SegmentReader::SegmentReader() = default;

SegmentReader::~SegmentReader() = default;

bool SegmentReader::LoadMap(SegmentTransport* transport,
                            const MediaSegment& segment,
                            std::string* error) {
  const SegmentMap& map = segment.map;
  const std::string id = map.url + "@" + std::to_string(map.offset) + "+" +
                         std::to_string(map.length);
  if (id == map_id_) {
    return true;
  }
  map_id_.clear();
  auto data = std::make_shared<std::vector<uint8_t>>();
  if (!transport->FetchSegmentBytes(map.url, map.offset, map.length, data.get(),
                                    error) ||
      (map.key.method == SegmentKey::Method::kAes128 &&
       !transport->Decrypt(map.key, segment.sequence, data.get(), 0, error))) {
    return false;
  }
  map_data_ = std::move(data);
  map_id_ = id;
  return true;
}

bool SegmentReader::LoadSegment(SegmentTransport* transport,
                                const MediaSegment& segment,
                                std::vector<uint8_t>* data,
                                std::string* error,
                                int64_t* bytes,
                                int64_t* rate) {
  data->clear();
  if (segment.initialization) {
    if (!LoadMap(transport, segment, error)) {
      return false;
    }
    data->assign(map_data_->begin(), map_data_->end());
  }
  const size_t from = data->size();
  if (!transport->FetchSegmentBytes(segment.url, segment.offset, segment.length,
                                    data, error, rate,
                                    TakePrefetch(segment)) ||
      (segment.key.method == SegmentKey::Method::kAes128 &&
       !transport->Decrypt(segment.key, segment.sequence, data, from, error))) {
    return false;
  }
  if (bytes) {
    *bytes = static_cast<int64_t>(data->size() - from);
  }
  return true;
}

bool SegmentReader::OpenWebVtt(SegmentTransport* transport,
                               const MediaSegment& segment,
                               int64_t mpegts_around,
                               std::string* error) {
  std::vector<uint8_t> data;
  if (!LoadSegment(transport, segment, &data, error)) {
    return false;
  }
  int64_t mpegts = 0;
  std::vector<WebVttCue> cues;
  if (!ParseSegmentedWebVtt(std::string(data.begin(), data.end()), &mpegts,
                            &cues)) {
    *error = segment.url + ": not WebVTT";
    return false;
  }
  const int64_t base = TsReader::TicksToMicros(
      TsReader::Nearest(mpegts, TsReader::MicrosToTicks(mpegts_around)));
  for (const WebVttCue& cue : cues) {
    EncodedPacket packet;
    packet.stream_index = 0;
    packet.pts = packet.dts = base + cue.start;
    packet.duration = cue.end - cue.start;
    packet.keyframe = true;
    packet.buffer = PacketBuffer::Copy(
        reinterpret_cast<const uint8_t*>(cue.text.data()), cue.text.size());
    text_.push_back(std::move(packet));
  }
  std::stable_sort(text_.begin(), text_.end(),
                   [](const EncodedPacket& a, const EncodedPacket& b) {
                     return a.dts < b.dts;
                   });
  text_open_ = true;
  return true;
}

bool SegmentReader::OpenMedia(
    SegmentTransport* transport,
    const MediaSegment& segment,
    bool map_only,
    int64_t ts_unwrap_around,
    std::function<void()> on_most_read,
    std::vector<std::pair<StreamInfo, int64_t>>* streams,
    bool* is_mp4,
    std::string* error,
    int64_t* loaded_bytes,
    int64_t* loaded_rate) {
  streams->clear();
  *is_mp4 = false;
  if (loaded_bytes) {
    *loaded_bytes = 0;
  }
  if (loaded_rate) {
    *loaded_rate = -1;
  }
  if (segment.key.method == SegmentKey::Method::kOther ||
      (segment.initialization &&
       segment.map.key.method == SegmentKey::Method::kOther)) {
    *error = "HLS encryption other than AES-128 (EXT-X-KEY) needs FFmpeg";
    return false;
  }
  const bool whole = segment.key.method == SegmentKey::Method::kAes128;
  const bool map_only_probe = map_only && segment.initialization;
  std::unique_ptr<DataSource> source;
  if (map_only_probe) {
    if (!LoadMap(transport, segment, error)) {
      return false;
    }
    source = CreateMemoryDataSource(*map_data_);
  } else if (whole) {
    std::vector<uint8_t> data;
    if (!LoadSegment(transport, segment, &data, error, loaded_bytes,
                     loaded_rate)) {
      return false;
    }
    source = CreateMemoryDataSource(std::move(data));
  } else {
    if (segment.initialization && !LoadMap(transport, segment, error)) {
      return false;
    }
    source = TakePrefetch(segment);
    if (!source) {
      source = transport->opener()(segment.url, error);
      if (!source) {
        return false;
      }
    }
  }
  ahead_ = false;
  measured_ = false;
  std::unique_ptr<TsReader> reader;
  std::unique_ptr<Mp4Demuxer> mp4;
  if (segment.initialization && (whole || map_only_probe)) {
    mp4 = std::make_unique<Mp4Demuxer>();
    if (!mp4->Open(std::move(source), error, segment.url,
                   transport->opener())) {
      *error = segment.url + ": " + *error;
      return false;
    }
  } else {
    source_ = std::move(source);
    streamed_ = !whole;
    transport->Track(source_.get());
  }
  if (segment.initialization && !whole && !map_only_probe) {
    auto input = std::make_unique<SegmentStream>(
        map_data_, source_.get(), std::max<int64_t>(segment.offset, 0),
        segment.length, std::move(on_most_read));
    stream_ = input.get();
    mp4 = std::make_unique<Mp4Demuxer>();
    if (!mp4->Open(std::move(input), error, segment.url,
                   transport->opener())) {
      *error = segment.url + ": " + *error;
      return false;
    }
  }
  if (mp4) {
    *is_mp4 = true;
    for (const StreamInfo& info : mp4->media_info().streams) {
      streams->emplace_back(info, mp4->media_info().start_time);
    }
  } else {
    reader = std::make_unique<TsReader>(source_.get());
    const int64_t begin = !whole && segment.offset >= 0 ? segment.offset : 0;
    reader->SetRange(
        begin, !whole && segment.length >= 0 ? begin + segment.length : -1);
    reader->Restart(begin, ts_unwrap_around);
    if (!reader->Probe(kSegmentProbeBytes, error)) {
      *error = segment.url + ": " + *error;
      return false;
    }
    for (const TsStream& stream : reader->streams()) {
      streams->emplace_back(stream.info, stream.first_pts);
    }
  }
  reader_ = std::move(reader);
  mp4_ = std::move(mp4);
  return true;
}

void SegmentReader::Close(SegmentTransport* transport, bool keep_prefetch) {
  reader_.reset();
  mp4_.reset();
  stream_ = nullptr;
  streamed_ = false;
  text_open_ = false;
  text_.clear();
  if (!keep_prefetch) {
    prefetch_.reset();
  }
  if (transport) {
    transport->Untrack(source_.get());
  }
  source_.reset();
}

DemuxerReadResult SegmentReader::ReadPacket(
    SegmentTransport* transport,
    const MediaSegment& segment,
    const std::function<void()>& on_most_read,
    EncodedPacket* packet,
    std::string* error) {
  transport->Track(source_.get());
  int64_t offset = 0;
  DemuxerReadResult result = DemuxerReadResult::kEndOfStream;
  if (text_open_) {
    if (!text_.empty()) {
      *packet = std::move(text_.front());
      text_.pop_front();
      result = DemuxerReadResult::kOk;
    }
    return result;
  }
  if (mp4_) {
    if (transport->aborted() || transport->interrupted()) {
      return DemuxerReadResult::kAborted;
    }
    transport->SetActiveMp4(mp4_.get());
    result = mp4_->Read(packet);
    transport->SetActiveMp4(nullptr);
  } else {
    result = reader_->Read(packet, &offset);
  }
  if (result == DemuxerReadResult::kAborted || transport->aborted() ||
      transport->interrupted()) {
    return DemuxerReadResult::kAborted;
  }
  if (result == DemuxerReadResult::kOk && !ahead_) {
    bool most = !streamed_;
    if (stream_) {
      most = stream_->most_read();
    } else if (streamed_) {
      const int64_t begin = std::max<int64_t>(segment.offset, 0);
      const int64_t size =
          segment.length >= 0 ? segment.length : source_->size() - begin;
      most = size > 0 && offset - begin >= size - size / 4;
    }
    if (most && on_most_read) {
      on_most_read();
    }
  }
  if (result == DemuxerReadResult::kError) {
    if (transport->Failed()) {
      return DemuxerReadResult::kAborted;
    }
    *error = segment.url + ": " + (mp4_ ? mp4_->error() : reader_->error());
    return result;
  }
  return result;
}

void SegmentReader::PrefetchNext(SegmentTransport* transport,
                                 const MediaSegment& current,
                                 const MediaSegment& next) {
  if (next.url == current.url && next.offset >= 0 && current.offset >= 0) {
    return;
  }
  if (next.offset > 0 || next.key.method == SegmentKey::Method::kOther) {
    return;
  }
  std::string error;
  prefetch_ = transport->opener()(next.url, &error);
  if (!prefetch_) {
    return;
  }
  if (!prefetch_->reads_ahead()) {
    prefetch_ =
        CreatePrefetchingDataSource(std::move(prefetch_), kPrefetchBytes);
  }
  prefetch_url_ = next.url;
  prefetch_sequence_ = next.sequence;
  LOGD("segment %lld requested ahead", static_cast<long long>(next.sequence));
}

void SegmentReader::KeepRangeSourceAsPrefetch(SegmentTransport* transport,
                                              const MediaSegment& current,
                                              const MediaSegment& next) {
  if (!streamed_ || !source_ || text_open_) {
    return;
  }
  if (next.url == current.url && next.offset >= 0 && current.offset >= 0) {
    reader_.reset();
    mp4_.reset();
    stream_ = nullptr;
    if (transport) {
      transport->Untrack(source_.get());
    }
    prefetch_ = std::move(source_);
    prefetch_url_ = next.url;
    prefetch_sequence_ = next.sequence;
  }
}

std::unique_ptr<DataSource> SegmentReader::TakePrefetch(
    const MediaSegment& segment) {
  std::unique_ptr<DataSource> source = std::move(prefetch_);
  if (source && (prefetch_url_ != segment.url ||
                 prefetch_sequence_ != segment.sequence)) {
    source.reset();
  }
  return source;
}

void SegmentReader::ClearInterrupt() {
  if (mp4_) {
    mp4_->ClearInterrupt();
  } else if (source_) {
    source_->ClearInterrupt();
  }
}

void SegmentReader::ConfigureAnnexB(int source_index, const VideoConfig& info) {
  if (mp4_ && annexb_.Initialize(info)) {
    annexb_stream_ = source_index;
  }
}

void SegmentReader::MaybeConvertToAnnexB(int source_index,
                                         EncodedPacket* packet) const {
  if (source_index == annexb_stream_ && mp4_ && packet->buffer) {
    std::shared_ptr<const PacketBuffer> annexb =
        ToAnnexB(annexb_, *packet->buffer, packet->keyframe);
    if (annexb) {
      packet->buffer = std::move(annexb);
    }
  }
}

int64_t SegmentReader::streamed_bytes() const {
  return stream_ ? stream_->bytes() : (source_ ? source_->size() : -1);
}

}  // namespace lychee
