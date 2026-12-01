#ifndef LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_DEMUXER_H_
#define LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_DEMUXER_H_

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "backends/demuxers/mp4/mp4_types.h"
#include "media/data_source.h"
#include "media/demuxer.h"
#include "media/util/annexb.h"

namespace lychee {

namespace mp4 {
class FragmentState;
}  // namespace mp4

// MP4 and QuickTime files (ISO/IEC 14496-12), for builds without FFmpeg:
// sample tables in the moov box, fragmented MP4 (moof boxes after a moov
// with mvex), or both. Video, audio, tx3g (mov_text), boxed WebVTT and
// IMSC text/image subtitle tracks; codec configuration is passed through as
// the container stores it (avcC, hvcC, AudioSpecificConfig, ALAC cookie,
// tx3g entry).
class Mp4Demuxer : public Demuxer {
 public:
  Mp4Demuxer();
  ~Mp4Demuxer() override;

  const char* name() const override { return "mp4"; }
  bool Open(const std::string& url, std::string* error) override;
  // Reads |source| instead of a URL (tests, the fuzzer).
  bool Open(std::unique_ptr<DataSource> source,
            std::string* error,
            const std::string& base_url = {},
            DataSourceOpener opener = {});
  const MediaInfo& media_info() const override { return media_info_; }
  void SetEnabledStreams(const std::vector<int>& stream_indices) override;
  DemuxerReadResult Read(EncodedPacket* packet) override;
  bool Seek(int64_t time) override;
  void Interrupt() override;
  // Resumes a parked segment reader without repositioning it (live HLS).
  void ClearInterrupt() override;
  void Abort() override;
  std::string error() const override { return error_; }
  int64_t download_rate() const override {
    return source_ ? source_->transfer_rate() : -1;
  }

 private:
  mp4::IoContext MakeIo();
  bool ReadFromRun(mp4::Track* track, uint8_t* data);
  bool IsKeyframe(mp4::Track* track,
                  size_t index,
                  AnnexBConverter::Picture picture);
  AnnexBConverter::Picture Probe(const mp4::Track& track, size_t index);
  size_t KeyframeBySlices(mp4::Track* track, int64_t time, size_t fallback);
  DemuxerReadResult Fail(int64_t at, const char* reason, const char* detail);
  bool aborted() const { return aborted_ || interrupted_; }
  bool ReadSubtitleResource(std::string_view uri, std::vector<uint8_t>* bytes);

  std::string base_url_;
  DataSourceOpener opener_;
  std::unique_ptr<DataSource> subtitle_resource_;

  std::mutex source_mutex_;
  std::unique_ptr<DataSource> source_;
  MediaInfo media_info_;
  std::vector<mp4::Track> tracks_;
  std::deque<EncodedPacket> subtitle_packets_;
  int64_t file_size_ = -1;
  std::unique_ptr<mp4::FragmentState> fragments_;
  int64_t read_end_ = -1;

  std::atomic<bool> aborted_{false};
  std::atomic<bool> interrupted_{false};
  std::string error_;
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_DEMUXER_H_
