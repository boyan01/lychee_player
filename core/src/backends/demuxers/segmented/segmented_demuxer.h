#ifndef LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENTED_DEMUXER_H_
#define LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENTED_DEMUXER_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "backends/demuxers/segmented/segment_reader.h"
#include "backends/demuxers/segmented/segmented_playlist.h"
#include "media/data_source.h"
#include "media/demuxer.h"

namespace lychee {

// Adaptive multi-rendition segmented demuxer shared by HLS and DASH.
// Hosts either provide a text playlist parser (HLS M3U8) via
// set_playlist_parser() or generate playlists directly (DASH MPD) via
// set_playlist_source().
class SegmentedDemuxer : public Demuxer {
 public:
  SegmentedDemuxer();
  ~SegmentedDemuxer() override;

  const char* name() const override { return format_name_; }
  bool Open(const std::string& url, std::string* error) override;
  virtual bool Open(std::unique_ptr<DataSource> source,
                    const std::string& url,
                    std::string* error);
  const MediaInfo& media_info() const override { return media_info_; }
  bool ConfigureStream(int stream) override;
  void ClearInterrupt() override;
  void SetEnabledStreams(const std::vector<int>& stream_indices) override;
  DemuxerReadResult Read(EncodedPacket* packet) override;
  bool Seek(int64_t time) override;
  void Interrupt() override;
  void Abort() override;
  std::string error() const override { return error_; }
  int64_t download_rate() const override {
    return estimate_ > 0 ? estimate_ : -1;
  }
  std::vector<VariantInfo> variants() const override { return variants_; }
  int current_variant() const override { return current_variant_; }
  void SetVariantPolicy(int pinned, int64_t max_bandwidth) override;
  bool live_window(LiveWindow* window) const override;

  using Opener = SegmentTransport::Opener;
  void set_opener(Opener opener) { transport_.set_opener(std::move(opener)); }

  struct Clock {
    std::function<int64_t()> now;
    std::function<bool(int64_t until)> wait;
  };
  void set_clock(Clock clock) { clock_ = std::move(clock); }

  void set_refuse_subtitles(bool refuse) { refuse_subtitles_ = refuse; }

 protected:
  void set_format_name(const char* name) { format_name_ = name; }

  using PlaylistSource = std::function<bool(const std::string& url,
                                            MediaPlaylist* playlist,
                                            std::string* error)>;
  void set_playlist_source(PlaylistSource source) {
    playlist_source_ = std::move(source);
  }

  using PlaylistParser = std::function<bool(const std::string& text,
                                            const std::string& final_url,
                                            MediaPlaylist* playlist,
                                            std::string* error)>;
  void set_playlist_parser(PlaylistParser parser) {
    playlist_parser_ = std::move(parser);
  }

  // Tracked fetch helpers exposed for playlist/manifest subclasses (e.g. DASH
  // MPD and sidx fetches) so Interrupt()/Abort() cancel them uniformly.
  bool ReadSource(std::unique_ptr<DataSource> source,
                  const std::string& url,
                  int64_t max_bytes,
                  const char* what,
                  std::string* data,
                  std::string* final_url,
                  std::string* error) {
    return transport_.ReadSource(std::move(source), url, max_bytes, what, data,
                                 final_url, error);
  }
  bool FetchBytes(const std::string& url,
                  int64_t offset,
                  int64_t length,
                  int64_t max_bytes,
                  const char* what,
                  std::string* data,
                  std::string* final_url,
                  std::string* error) {
    return transport_.FetchBytes(url, offset, length, max_bytes, what, data,
                                 final_url, error);
  }

 private:
  struct Segment : MediaSegment {
    // Playlist time: from the start of the first segment known.
    int64_t start = 0;
  };

  struct Rendition {
    std::string url;
    bool loaded = false;
    int64_t resume = kNoTimestamp;
    int video = -1;
    int variant = -1;
    bool own_audio = false;
    std::optional<MediaRendition> muxed_audio;
    std::vector<Segment> segments;
    size_t current = 0;
    bool live = false;
    bool ended = false;
    bool event = false;
    int64_t listed_from = 0;
    int64_t target_duration = 0;
    int64_t last_reload = 0;
    bool last_reload_changed = true;
    int reload_failures = 0;
    MediaType only = MediaType::kUnknown;
    std::vector<int> streams;
    int64_t origin = 0;
    bool opened = false;

    SegmentReader segment;
    std::vector<int> stream_map;
    int64_t offset = 0;

    EncodedPacket next;
    int next_variant = -1;
    bool has_next = false;
    bool at_end = false;
    std::vector<int64_t> skip_until;
  };

  bool LoadPlaylist(std::unique_ptr<DataSource> source,
                    const std::string& url,
                    MediaPlaylist* playlist,
                    std::string* final_url,
                    std::string* error);
  bool Start(Rendition* r,
             const MediaPlaylist& playlist,
             std::string* error,
             std::vector<StreamInfo>* probe = nullptr);
  void Load(Rendition* r, const MediaPlaylist& playlist);
  bool AddAudioGroup(const std::string& group,
                     const std::vector<MediaRendition>& audio,
                     const Rendition* muxed,
                     int* group_index,
                     std::string* error);
  void AddMuxedAudio(Rendition* r,
                     int group,
                     const std::optional<MediaRendition>& declared,
                     std::vector<StreamInfo>* formats);
  bool AddVariants(const std::vector<MediaVariant>& variants,
                   int pick,
                   const std::vector<MediaRendition>& audio,
                   int initial_group,
                   std::string* error);
  int VariantIndex(const MediaVariant& variant) const;
  bool Merge(Rendition* r, const MediaPlaylist& playlist);
  size_t LiveStart(const Rendition& r) const;
  void UpdateWindow(const Rendition& r);
  void ReloadForSeek();
  bool OpenSegment(Rendition* r,
                   std::string* error,
                   std::vector<StreamInfo>* probe = nullptr);
  bool OpenWebVttSegment(Rendition* r, std::string* error);
  bool Measure(int64_t rate, int64_t bytes);
  size_t AffordedRung(const Rendition& r) const;
  void Adapt(Rendition* r);
  void Prefetch(Rendition* r);
  DemuxerReadResult WaitForSegments(Rendition* r);
  DemuxerReadResult ReadFrom(Rendition* r, EncodedPacket* packet);
  bool Enabled(const Rendition& r) const;
  void Position(Rendition* r, int64_t time);
  int64_t Now() const;

  SegmentTransport transport_;
  PlaylistSource playlist_source_;
  PlaylistParser playlist_parser_;
  const char* format_name_ = "hls";
  bool started_ = false;
  bool refuse_subtitles_ = false;
  Clock clock_;

  std::vector<std::unique_ptr<Rendition>> renditions_;
  std::vector<MediaVariant> ladder_;
  size_t rung_ = 0;
  int64_t estimate_ = 0;
  std::vector<VariantInfo> variants_;
  std::vector<std::pair<std::string, std::string>> variant_keys_;
  std::atomic<int> pinned_{-1};
  std::atomic<int64_t> max_bandwidth_{0};
  int current_variant_ = -1;
  mutable std::mutex window_mutex_;
  LiveWindow window_;
  bool has_window_ = false;
  std::map<int64_t, int64_t> offsets_;

  MediaInfo media_info_;
  std::vector<bool> enabled_;
  std::vector<bool> need_keyframe_;
  int64_t last_dts_ = kNoTimestamp;
  std::vector<int64_t> delivered_;
  std::string error_;
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENTED_DEMUXER_H_
