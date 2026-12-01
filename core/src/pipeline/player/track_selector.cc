#include "pipeline/player/track_selector.h"

#include <algorithm>

namespace lychee {

namespace {

// The video stream automatic variant selection plays: the adaptive one,
// which the demuxer moves between variants; without one (FFmpeg's HLS,
// each variant on its own stream) the highest within |cap| (0: any), or
// the lowest. -1 without variants.
int AutoVariantStream(const std::vector<VariantInfo>& variants, int64_t cap) {
  int best = -1;
  for (size_t i = 0; i < variants.size(); ++i) {
    const VariantInfo& v = variants[i];
    if (v.adaptive) {
      return v.stream;
    }
    if (best < 0) {
      best = static_cast<int>(i);
      continue;
    }
    const VariantInfo& b = variants[best];
    const bool v_fits = cap <= 0 || v.bandwidth <= cap;
    const bool b_fits = cap <= 0 || b.bandwidth <= cap;
    if (v_fits != b_fits ? v_fits
        : v_fits         ? v.bandwidth > b.bandwidth
                         : v.bandwidth < b.bandwidth) {
      best = static_cast<int>(i);
    }
  }
  return best >= 0 ? variants[best].stream : -1;
}

}  // namespace

void TrackSelector::Reset() {
  variants_.clear();
  variant_switches_.clear();
  variant_logged_ = -1;
  selected_variant_ = -1;
  audio_preference_ = kUnchanged;
}

void TrackSelector::AdoptItemVariants(std::vector<VariantInfo> variants) {
  variants_ = std::move(variants);
  selected_variant_ = -1;
  audio_preference_ = kUnchanged;
  variant_logged_ = -1;
  variant_switches_.clear();
}

void TrackSelector::AdoptJoinedSwitches(
    std::deque<std::pair<int64_t, int>> switches) {
  variant_switches_ = std::move(switches);
}

void TrackSelector::RecordVariantSwitch(
    int64_t pts,
    int variant,
    int64_t now,
    std::deque<std::pair<int64_t, int>>* joined_switches) {
  auto& switches = joined_switches ? *joined_switches : variant_switches_;
  if (variant >= 0 && (switches.empty() || switches.back().second != variant)) {
    switches.emplace_back(pts, variant);
  }
  // Keep the one playing.
  while (switches.size() > 1 && switches[1].first <= now) {
    switches.pop_front();
  }
}

void TrackSelector::ClearSwitches() {
  variant_switches_.clear();
}

void TrackSelector::SetMaxBitrate(int64_t bitrate) {
  max_bitrate_ = std::max<int64_t>(bitrate, 0);
}

bool TrackSelector::SelectVariant(int index) {
  if (index < -1 || index >= static_cast<int>(variants_.size())) {
    return false;
  }
  selected_variant_ = index;
  return true;
}

int TrackSelector::InitialVideoStream(const MediaInfo& info,
                                      const std::vector<VariantInfo>& variants,
                                      bool video_enabled) const {
  if (!video_enabled) {
    return -1;
  }
  const int stream = AutoVariantStream(variants, max_bitrate_);
  return stream >= 0 ? stream : info.default_video_stream;
}

int TrackSelector::InitialVideoStream(const MediaInfo& info,
                                      bool video_enabled) const {
  return InitialVideoStream(info, variants_, video_enabled);
}

int TrackSelector::AudioForVideo(const MediaInfo& info,
                                 int video,
                                 int preferred,
                                 int current) const {
  const auto& streams = info.streams;
  const int group = video >= 0 ? streams[video].audio_group : -1;
  if (group < 0 || preferred == -1) {
    return preferred == kUnchanged ? current : preferred;
  }
  const int fallback = info.audio_group_defaults[group];
  if (preferred == kUnchanged) {
    return current >= 0 && streams[current].audio_group == group ? current
                                                                 : fallback;
  }
  const StreamInfo& wanted = streams[preferred];
  if (wanted.audio_group < 0 || wanted.audio_group == group) {
    return preferred;
  }
  int same_language = -1;
  for (const StreamInfo& candidate : streams) {
    if (candidate.type != MediaType::kAudio || candidate.audio_group != group ||
        candidate.role != wanted.role) {
      continue;
    }
    if (!wanted.title.empty() && candidate.title == wanted.title) {
      return candidate.index;
    }
    if (same_language < 0 && !wanted.language.empty() &&
        candidate.language == wanted.language) {
      same_language = candidate.index;
    }
  }
  return same_language >= 0 ? same_language : fallback;
}

int TrackSelector::AudioForVideo(const MediaInfo& info,
                                 int video,
                                 int current) const {
  return AudioForVideo(info, video, audio_preference_, current);
}

void TrackSelector::ApplyPolicyToDemuxer(Demuxer* demuxer) const {
  if (!demuxer) {
    return;
  }
  const bool pinned = selected_variant_ >= 0 &&
                      selected_variant_ < static_cast<int>(variants_.size());
  demuxer->SetVariantPolicy(
      pinned && variants_[selected_variant_].adaptive ? selected_variant_ : -1,
      max_bitrate_);
}

int TrackSelector::DesiredVideoStream() const {
  if (variants_.empty()) {
    return -1;
  }
  const bool pinned = selected_variant_ >= 0 &&
                      selected_variant_ < static_cast<int>(variants_.size());
  return pinned ? variants_[selected_variant_].stream
                : AutoVariantStream(variants_, max_bitrate_);
}

int TrackSelector::PlayingVariant(int64_t now) const {
  if (variant_switches_.empty()) {
    return -1;
  }
  int variant = variant_switches_.front().second;
  for (const auto& [pts, switched_to] : variant_switches_) {
    if (pts > now) {
      break;
    }
    variant = switched_to;
  }
  return variant < static_cast<int>(variants_.size()) ? variant : -1;
}

int64_t TrackSelector::PlayingBandwidth(int64_t now) const {
  const int variant = PlayingVariant(now);
  return variant >= 0 ? variants_[variant].bandwidth : 0;
}

bool TrackSelector::ConsumeVariantChange(int64_t now,
                                         int* variant,
                                         int64_t* bandwidth) {
  const int current = PlayingVariant(now);
  if (current < 0 || current == variant_logged_) {
    return false;
  }
  variant_logged_ = current;
  *variant = current;
  *bandwidth = variants_[current].bandwidth;
  return true;
}

std::vector<int> TrackSelector::TrackStreams(
    const MediaInfo& info,
    const ExternalSubtitleManager& external) const {
  std::vector<int> streams;
  for (const StreamInfo& stream : info.streams) {
    if (stream.type == MediaType::kVideo || stream.type == MediaType::kAudio ||
        stream.type == MediaType::kSubtitle) {
      streams.push_back(stream.index);
    }
  }
  external.AppendStreamIds(&streams);
  return streams;
}

std::vector<TrackInfo> TrackSelector::BuildTracks(
    const MediaInfo& info,
    const ExternalSubtitleManager& external,
    int video_stream,
    int audio_stream,
    int subtitle_stream) const {
  std::vector<TrackInfo> tracks;
  for (int index : TrackStreams(info, external)) {
    ExternalSubtitleInfo ext;
    if (external.GetTrackInfo(index, &ext)) {
      TrackInfo track;
      track.type = MediaType::kSubtitle;
      track.stream_index = index;
      track.selected = index == subtitle_stream;
      track.codec = std::move(ext.codec);
      track.language = std::move(ext.language);
      track.title = std::move(ext.title);
      track.external = true;
      tracks.push_back(std::move(track));
      continue;
    }
    const StreamInfo& stream = info.streams[index];
    TrackInfo track;
    track.type = stream.type;
    track.stream_index = stream.index;
    track.selected = index == video_stream || index == audio_stream ||
                     index == subtitle_stream;
    track.language = stream.language;
    track.title = stream.title;
    track.is_default = stream.default_track;
    track.forced = stream.forced;
    track.role = stream.role;
    track.bitrate = stream.bitrate;
    switch (stream.type) {
      case MediaType::kVideo:
        track.codec = stream.video.codec_name;
        track.width = stream.video.display_width();
        track.height = stream.video.height;
        break;
      case MediaType::kAudio:
        track.codec = stream.audio.codec_name;
        track.sample_rate = stream.audio.sample_rate;
        track.channels = stream.audio.channels;
        break;
      default:
        track.codec = stream.subtitle.codec_name;
        break;
    }
    tracks.push_back(std::move(track));
  }
  return tracks;
}

std::optional<VariantSnapshot> TrackSelector::VariantInfoAt(
    int index,
    const MediaInfo& info,
    const ExternalSubtitleManager& external,
    int64_t now) const {
  if (index < 0 || index >= static_cast<int>(variants_.size())) {
    return std::nullopt;
  }
  VariantSnapshot snapshot{variants_[index]};
  const int stream = snapshot.variant.stream;
  if (stream >= 0 && stream < static_cast<int>(info.streams.size()) &&
      info.streams[stream].type == MediaType::kVideo) {
    const std::vector<int> tracks = TrackStreams(info, external);
    const auto it = std::find(tracks.begin(), tracks.end(), stream);
    if (it != tracks.end()) {
      snapshot.track = static_cast<int>(it - tracks.begin());
    }
  }
  snapshot.playing = PlayingVariant(now) == index;
  snapshot.selected = selected_variant_ == index;
  return snapshot;
}

}  // namespace lychee
