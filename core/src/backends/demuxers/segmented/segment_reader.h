#ifndef LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENT_READER_H_
#define LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENT_READER_H_

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "backends/demuxers/mp2t/ts_reader.h"
#include "backends/demuxers/mp4/mp4_demuxer.h"
#include "backends/demuxers/segmented/segmented_playlist.h"
#include "media/data_source.h"
#include "media/demuxer.h"
#include "media/encoded_packet.h"
#include "media/stream_info.h"
#include "media/util/annexb.h"

namespace lychee {

class SegmentStream;

// Shared network/file fetch, AES-128 key cache, and cross-thread interrupt or
// abort coordination across one SegmentedDemuxer and its host (HLS/DASH).
class SegmentTransport {
 public:
  using Opener = DataSourceOpener;

  void set_opener(Opener opener) { opener_ = std::move(opener); }
  const Opener& opener() const { return opener_; }

  // Tracks |source| so Interrupt() / Abort() can wake blocking reads; pass
  // nullptr when a read finishes. Untrack() only clears active_ if it matches.
  void Track(DataSource* source);
  void Untrack(DataSource* source);
  // Registers the currently active Mp4Demuxer around its Read() call.
  void SetActiveMp4(Mp4Demuxer* mp4);

  bool Failed();
  bool aborted() const { return aborted_; }
  bool interrupted() const { return interrupted_; }

  void Interrupt();
  void Abort();
  // Clears interrupted_ under the transport lock and invokes |after| before
  // releasing it (unless aborted_), so open readers can clear too.
  void ClearInterrupt(const std::function<void()>& after);
  // Waits until |wait_micros| elapses or Interrupt()/Abort() fires.
  void WaitFor(int64_t wait_micros);

  // Reads an already-opened |source| to EOF into |data|, bounded by
  // |max_bytes|. Sets |final_url| if non-null.
  bool ReadSource(std::unique_ptr<DataSource> source,
                  const std::string& url,
                  int64_t max_bytes,
                  const char* what,
                  std::string* data,
                  std::string* final_url,
                  std::string* error);

  // Opens |url| (with optional byte range when length >= 0 or offset > 0),
  // bounded by |max_bytes|. Updates |final_url| when |length| < 0 if non-null.
  bool FetchBytes(const std::string& url,
                  int64_t offset,
                  int64_t length,
                  int64_t max_bytes,
                  const char* what,
                  std::string* data,
                  std::string* final_url,
                  std::string* error);

  // Appends |length| bytes (-1: all) of |url| from |offset| (-1: 0) to
  // |data|, and records the source's transfer_rate() in |rate| if given.
  bool FetchSegmentBytes(const std::string& url,
                         int64_t offset,
                         int64_t length,
                         std::vector<uint8_t>* data,
                         std::string* error,
                         int64_t* rate = nullptr,
                         std::unique_ptr<DataSource> source = nullptr);

  // Decrypts |data| from |from| on using AES-128-CBC (keys cached per URL).
  bool Decrypt(const SegmentKey& key,
               int64_t sequence,
               std::vector<uint8_t>* data,
               size_t from,
               std::string* error);

 private:
  Opener opener_ = CreateSharedOpener();
  std::mutex mutex_;
  std::condition_variable wake_;
  DataSource* active_ = nullptr;
  Mp4Demuxer* active_mp4_ = nullptr;
  std::map<std::string, std::array<uint8_t, 16>> keys_;
  std::atomic<bool> aborted_{false};
  std::atomic<bool> interrupted_{false};
};

// Reads, decrypts, buffers, prefetches, and decodes packets from individual
// TS, fMP4, or WebVTT segments belonging to one rendition.
class SegmentReader {
 public:
  SegmentReader();
  ~SegmentReader();

  // Loads |segment| (init map + media/WebVTT) into memory, decrypting if
  // needed, and reports transferred |bytes| and |rate|.
  bool LoadSegment(SegmentTransport* transport,
                   const MediaSegment& segment,
                   std::vector<uint8_t>* data,
                   std::string* error,
                   int64_t* bytes = nullptr,
                   int64_t* rate = nullptr);

  // Opens a TS or fMP4 segment and probes its streams as (StreamInfo,
  // first_pts) pairs. When |map_only| is true, only the fMP4 initialization
  // section is loaded and probed. For non-streamed whole segments, records
  // transferred bytes and rate in |loaded_bytes| / |loaded_rate|.
  bool OpenMedia(SegmentTransport* transport,
                 const MediaSegment& segment,
                 bool map_only,
                 int64_t ts_unwrap_around,
                 std::function<void()> on_most_read,
                 std::vector<std::pair<StreamInfo, int64_t>>* streams,
                 bool* is_mp4,
                 std::string* error,
                 int64_t* loaded_bytes = nullptr,
                 int64_t* loaded_rate = nullptr);

  // Loads and parses a standalone WebVTT segment relative to
  // |mpegts_around|.
  bool OpenWebVtt(SegmentTransport* transport,
                  const MediaSegment& segment,
                  int64_t mpegts_around,
                  std::string* error);

  // Closes active segment readers/sources. Keeps pending prefetch if
  // |keep_prefetch| is true.
  void Close(SegmentTransport* transport, bool keep_prefetch = false);

  // Reads the next packet from the open WebVTT, MP4, or TS segment. Returns
  // kEndOfStream when the segment is exhausted and |end_measured_bytes| /
  // |end_transfer_rate| (if open streamed) should be sampled before closing.
  DemuxerReadResult ReadPacket(SegmentTransport* transport,
                               const MediaSegment& segment,
                               const std::function<void()>& on_most_read,
                               EncodedPacket* packet,
                               std::string* error);

  // Starts prefetching |next| if it is a separate full resource (or offset 0).
  void PrefetchNext(SegmentTransport* transport,
                    const MediaSegment& current,
                    const MediaSegment& next);

  // Reuses the open streamed source as prefetch when |next| continues a byte
  // range in the same resource.
  void KeepRangeSourceAsPrefetch(SegmentTransport* transport,
                                 const MediaSegment& current,
                                 const MediaSegment& next);

  void ClearInterrupt();
  void ConfigureAnnexB(int source_index, const VideoConfig& info);
  void MaybeConvertToAnnexB(int source_index, EncodedPacket* packet) const;

  bool is_open() const { return reader_ || mp4_ || text_open_; }
  bool text_open() const { return text_open_; }
  bool has_mp4() const { return mp4_ != nullptr; }
  bool streamed() const { return streamed_; }
  bool has_source() const { return source_ != nullptr; }
  int64_t source_transfer_rate() const {
    return source_ ? source_->transfer_rate() : -1;
  }
  int64_t streamed_bytes() const;
  bool ahead() const { return ahead_; }
  void set_ahead(bool ahead) { ahead_ = ahead; }
  bool measured() const { return measured_; }
  void set_measured(bool measured) { measured_ = measured; }

 private:
  bool LoadMap(SegmentTransport* transport,
               const MediaSegment& segment,
               std::string* error);
  std::unique_ptr<DataSource> TakePrefetch(const MediaSegment& segment);

  std::string map_id_;
  std::shared_ptr<const std::vector<uint8_t>> map_data_;
  std::unique_ptr<DataSource> source_;
  bool streamed_ = false;
  std::unique_ptr<TsReader> reader_;
  std::unique_ptr<Mp4Demuxer> mp4_;
  SegmentStream* stream_ = nullptr;
  int annexb_stream_ = -1;
  AnnexBConverter annexb_;
  bool ahead_ = false;
  bool measured_ = false;
  std::unique_ptr<DataSource> prefetch_;
  std::string prefetch_url_;
  int64_t prefetch_sequence_ = -1;
  bool text_open_ = false;
  std::deque<EncodedPacket> text_;
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENT_READER_H_
