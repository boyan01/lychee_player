#ifndef LYCHEE_PIPELINE_PLAYER_TRACK_SELECTOR_H_
#define LYCHEE_PIPELINE_PLAYER_TRACK_SELECTOR_H_

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "media/demuxer.h"
#include "pipeline/player/external_subtitles.h"

namespace lychee {

// A single variant of the displayed item, with its public video track index.
struct VariantSnapshot {
  VariantInfo variant;
  int track = -1;
  bool playing = false;
  bool selected = false;
};

// An audio, video or subtitle stream of the open media.
struct TrackInfo {
  MediaType type = MediaType::kUnknown;
  // The container's stream index.
  int stream_index = -1;
  bool selected = false;
  std::string codec;
  std::string language;
  std::string title;
  int width = 0;
  int height = 0;
  int sample_rate = 0;
  int channels = 0;
  // A subtitle file added with Player::AddSubtitle().
  bool external = false;
  bool is_default = false;
  bool forced = false;
  TrackRole role = TrackRole::kMain;
  int64_t bitrate = 0;
};

// Manages stream/variant selection policy, audio-group pairing, active variant
// switch tracking, and public track/variant snapshots. Not thread-safe: callers
// synchronize access externally (Player holds |mutex_| across every call).
class TrackSelector {
 public:
  // A requested stream per type; kUnchanged if none was requested.
  static constexpr int kUnchanged = -2;

  void Reset();

  void AdoptItemVariants(std::vector<VariantInfo> variants);
  void AdoptJoinedSwitches(std::deque<std::pair<int64_t, int>> switches);
  void RecordVariantSwitch(
      int64_t pts,
      int variant,
      int64_t now,
      std::deque<std::pair<int64_t, int>>* joined_switches = nullptr);
  void ClearSwitches();

  int64_t max_bitrate() const { return max_bitrate_; }
  void SetMaxBitrate(int64_t bitrate);

  bool SelectVariant(int index);
  void ClearSelectedVariant() { selected_variant_ = -1; }
  int selected_variant() const { return selected_variant_; }
  int variant_count() const { return static_cast<int>(variants_.size()); }

  void SetAudioPreference(int stream) { audio_preference_ = stream; }
  int audio_preference() const { return audio_preference_; }

  int InitialVideoStream(const MediaInfo& info,
                         const std::vector<VariantInfo>& variants,
                         bool video_enabled) const;
  int InitialVideoStream(const MediaInfo& info, bool video_enabled) const;

  int AudioForVideo(const MediaInfo& info,
                    int video,
                    int preferred,
                    int current) const;
  int AudioForVideo(const MediaInfo& info, int video, int current) const;

  void ApplyPolicyToDemuxer(Demuxer* demuxer) const;
  int DesiredVideoStream() const;

  int PlayingVariant(int64_t now) const;
  int64_t PlayingBandwidth(int64_t now) const;
  // Returns true once when PlayingVariant(|now|) advances to a new variant.
  bool ConsumeVariantChange(int64_t now, int* variant, int64_t* bandwidth);

  std::vector<int> TrackStreams(const MediaInfo& info,
                                const ExternalSubtitleManager& external) const;
  std::vector<TrackInfo> BuildTracks(const MediaInfo& info,
                                     const ExternalSubtitleManager& external,
                                     int video_stream,
                                     int audio_stream,
                                     int subtitle_stream) const;
  std::optional<VariantSnapshot> VariantInfoAt(
      int index,
      const MediaInfo& info,
      const ExternalSubtitleManager& external,
      int64_t now) const;

 private:
  std::vector<VariantInfo> variants_;
  // Where the variant read changed, as (video pts, its index), from the one
  // playing on; and the one last reported as playing.
  std::deque<std::pair<int64_t, int>> variant_switches_;
  int variant_logged_ = -1;
  int selected_variant_ = -1;
  // An explicit audio selection, kept even when a group lacks a match.
  int audio_preference_ = kUnchanged;
  int64_t max_bitrate_ = 0;
};

}  // namespace lychee

#endif  // LYCHEE_PIPELINE_PLAYER_TRACK_SELECTOR_H_
