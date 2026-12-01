#ifndef LYCHEE_BACKENDS_PLATFORM_FFMPEG_FFMPEG_DEMUXER_H_
#define LYCHEE_BACKENDS_PLATFORM_FFMPEG_FFMPEG_DEMUXER_H_

#include <atomic>
#include <deque>
#include <string>
#include <vector>

#include "media/demuxer.h"

struct AVFormatContext;
struct AVPacket;

namespace lychee {

class FFmpegDemuxer : public Demuxer {
 public:
  // Every http(s) request of the input carries |headers|
  // (NormalizeHttpHeaders()): the input's and what FFmpeg's demuxers open
  // from it (HLS playlists, segments and keys).
  explicit FFmpegDemuxer(std::string headers = {});
  ~FFmpegDemuxer() override;

  const char* name() const override { return "ffmpeg"; }
  bool Open(const std::string& url, std::string* error) override;
  const MediaInfo& media_info() const override { return media_info_; }
  void SetEnabledStreams(const std::vector<int>& stream_indices) override;
  DemuxerReadResult Read(EncodedPacket* packet) override;
  bool Seek(int64_t time) override;
  void Interrupt() override;
  void Abort() override;
  std::string error() const override { return error_; }
  int64_t download_rate() const override;
  // HLS: each variant is a video stream of its own; nothing adapts.
  std::vector<VariantInfo> variants() const override { return variants_; }
  int current_variant() const override { return current_variant_; }

 private:
  static int InterruptCallback(void* opaque);
  // Adds what the input's AVIOContext fetched past |fetched| since
  // |began| (MonotonicMicros()) to the download rate's counts.
  void CountReceived(int64_t fetched, int64_t began);
  void BuildMediaInfo();
  // The next packet of an enabled stream from FFmpeg: 0, or FFmpeg's error
  // (AVERROR_EXIT once aborted or interrupted).
  int ReadNext(EncodedPacket* packet);
  // What Read() reports for ReadNext()'s error |ret|.
  DemuxerReadResult ReadFailed(int ret);
  // Timestamps that start over (or jump back) go on from where the
  // stream's previous packet ended.
  void ApplyDiscontinuity(int stream, EncodedPacket* packet);
  // Matroska keeps milliseconds, and FFmpeg moves a stream back by its
  // CodecDelay rounded to them: Opus's 312 samples (6.5 ms) as 7 ms. The
  // first block, at the delay's negative, gets the exact time, so that the
  // audio after the decoder drops the delay starts at 0, not 0.5 ms early.
  void ExactCodecDelay(int stream, EncodedPacket* packet) const;
  bool SeekFFmpeg(int64_t time);
  bool SeekToStart();
  // Matroska only: to the earliest block any stream's index knows, which
  // can be before the start. False if it did not seek.
  bool SeekMatroskaToFirstBlock();
  // Formats without an index: seeks to before |time| and reads up to it,
  // keeping the packets from the keyframe at or before it for Read().
  bool SeekByScanning(int64_t time);
  // At end of file: whether the data stopped short of the duration the
  // container declares.
  bool TruncatedAtEnd() const;

  const std::string headers_;
  AVFormatContext* format_context_ = nullptr;
  AVPacket* av_packet_ = nullptr;
  std::atomic<bool> aborted_{false};
  std::atomic<bool> interrupted_{false};
  MediaInfo media_info_;
  std::vector<bool> enabled_streams_;
  std::string error_;
  // HLS: the video streams FFmpeg tags with their variant's bandwidth,
  // the variant of each stream (-1 if none), and of the last video packet
  // read.
  std::vector<VariantInfo> variants_;
  std::vector<int> stream_variants_;
  int current_variant_ = -1;
  // The duration comes from the container's index rather than an estimate.
  bool declared_duration_ = false;
  // End of the data read since open or the last seek.
  int64_t read_end_ = kNoTimestamp;
  // The format allows timestamp discontinuities and has no index (MPEG-TS,
  // HLS): FFmpeg's seeks land wherever, and its timestamps may start over.
  bool discontinuous_ = false;
  // Read by a seek, for Read() to hand out first.
  std::deque<EncodedPacket> queued_;
  // Added to the timestamps after each discontinuity seen ([0] is 0), and
  // where the first one is on the timeline. Kept across seeks: the same
  // data gives the same offsets.
  std::vector<int64_t> offsets_;
  int64_t first_discontinuity_ = kNoTimestamp;
  struct Timeline {
    // Discontinuities this stream has passed since the open or seek.
    size_t passed = 0;
    // Where its next packet should start.
    int64_t next = kNoTimestamp;
  };
  std::vector<Timeline> timelines_;
  // Bytes FFmpeg's http fetched for the input, and the time those reads
  // took, written by the read thread for download_rate().
  bool measure_rate_ = false;
  std::atomic<int64_t> received_{0};
  std::atomic<int64_t> receive_micros_{0};
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_PLATFORM_FFMPEG_FFMPEG_DEMUXER_H_
