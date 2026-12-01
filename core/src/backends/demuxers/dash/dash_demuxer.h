#ifndef LYCHEE_BACKENDS_DEMUXERS_DASH_DASH_DEMUXER_H_
#define LYCHEE_BACKENDS_DEMUXERS_DASH_DASH_DEMUXER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "backends/demuxers/dash/mpd.h"
#include "backends/demuxers/segmented/segmented_demuxer.h"
#include "backends/demuxers/segmented/segmented_playlist.h"
#include "media/data_source.h"
#include "media/demuxer.h"

namespace lychee {

// MPEG-DASH (ISO/IEC 23009-1), static (VOD) manifests, for every build:
// FFmpeg's dashdec needs libxml2, which the shipped FFmpeg does not
// enable. The manifest's first Period becomes what SegmentedDemuxer plays: each
// video Representation (H.264 or HEVC, fragmented MP4 or MPEG-TS) a
// variant, adapting between those of one codec as HLS does
// (SetVariantPolicy(), the bandwidth estimate); each audio AdaptationSet
// an audio rendition (its highest-bandwidth Representation, with lang,
// Label and Role); each text AdaptationSet a subtitle rendition (a WebVTT
// sidecar file, or fMP4 IMSC/WebVTT segments). Segments come from
// SegmentTemplate ($Number$, $Time$, $RepresentationID$, $Bandwidth$;
// SegmentTimeline or @duration), SegmentList, or SegmentBase with a
// 'sidx' index, fetched once its Representation first plays.
class DashDemuxer : public Demuxer {
 public:
  using Opener = SegmentedDemuxer::Opener;

  DashDemuxer();
  ~DashDemuxer() override;

  // Whether |data| (the input's first bytes) looks like an MPD.
  static bool Detect(const uint8_t* data, size_t size);

  const char* name() const override { return demuxer_.name(); }
  bool Open(const std::string& url, std::string* error) override;
  // Takes the manifest's source, already opened by the format probe.
  bool Open(std::unique_ptr<DataSource> source,
            const std::string& url,
            std::string* error);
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

 private:
  // The playlist set_playlist_source() asks for: the master playlist at
  // the manifest's URL, else a Representation's.
  bool Playlist(const std::string& url,
                MediaPlaylist* playlist,
                std::string* error);

  SegmentedDemuxer demuxer_;
  DashManifest manifest_;
  // The manifest's URL after redirects, the master playlist made of it,
  // and the Representations its variants and renditions name
  // (adaptation set, representation).
  std::string url_;
  MediaPlaylist master_;
  struct Named {
    std::string url;
    size_t set = 0;
    size_t representation = 0;
  };
  std::vector<Named> named_;
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_DASH_DASH_DEMUXER_H_
