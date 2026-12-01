#ifndef LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_DEMUXER_H_
#define LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_DEMUXER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "backends/demuxers/hls/hls_playlist.h"
#include "backends/demuxers/segmented/segmented_demuxer.h"
#include "media/data_source.h"
#include "media/demuxer.h"

namespace lychee {

// HTTP Live Streaming (RFC 8216) with MPEG-TS or fragmented MP4
// (EXT-X-MAP) segments, for builds without FFmpeg. Parses M3U8 playlists and
// delegates playback, adaptation, live reload, and segment reading to
// SegmentedDemuxer.
class HlsDemuxer : public Demuxer {
 public:
  using Opener = SegmentedDemuxer::Opener;
  using Clock = SegmentedDemuxer::Clock;

  HlsDemuxer();
  ~HlsDemuxer() override;

  // Whether |data| (the input's first bytes) is an M3U playlist.
  static bool Detect(const uint8_t* data, size_t size);

  const char* name() const override { return demuxer_.name(); }
  bool Open(const std::string& url, std::string* error) override {
    return demuxer_.Open(url, error);
  }
  // Takes the playlist's source, already opened by the format probe.
  bool Open(std::unique_ptr<DataSource> source,
            const std::string& url,
            std::string* error) {
    return demuxer_.Open(std::move(source), url, error);
  }
  const MediaInfo& media_info() const override { return demuxer_.media_info(); }
  bool ConfigureStream(int stream) override {
    return demuxer_.ConfigureStream(stream);
  }
  void ClearInterrupt() override { demuxer_.ClearInterrupt(); }
  void SetEnabledStreams(const std::vector<int>& stream_indices) override {
    demuxer_.SetEnabledStreams(stream_indices);
  }
  DemuxerReadResult Read(EncodedPacket* packet) override {
    return demuxer_.Read(packet);
  }
  bool Seek(int64_t time) override { return demuxer_.Seek(time); }
  void Interrupt() override { demuxer_.Interrupt(); }
  void Abort() override { demuxer_.Abort(); }
  std::string error() const override { return demuxer_.error(); }
  int64_t download_rate() const override { return demuxer_.download_rate(); }
  std::vector<VariantInfo> variants() const override {
    return demuxer_.variants();
  }
  int current_variant() const override { return demuxer_.current_variant(); }
  void SetVariantPolicy(int pinned, int64_t max_bandwidth) override {
    demuxer_.SetVariantPolicy(pinned, max_bandwidth);
  }
  bool live_window(LiveWindow* window) const override {
    return demuxer_.live_window(window);
  }

  void set_opener(Opener opener) { demuxer_.set_opener(std::move(opener)); }
  void set_clock(Clock clock) { demuxer_.set_clock(std::move(clock)); }
  void set_refuse_subtitles(bool refuse) {
    demuxer_.set_refuse_subtitles(refuse);
  }

 private:
  SegmentedDemuxer demuxer_;
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_DEMUXER_H_
