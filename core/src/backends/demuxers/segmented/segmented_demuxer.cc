#define LOG_TAG "segmented"

#include "backends/demuxers/segmented/segmented_demuxer.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <string_view>
#include <utility>

#include "base/log.h"
#include "base/time.h"

namespace lychee {

namespace {

// Playlists are text; one of a day of segments is a few MB.
constexpr int64_t kMaxPlaylistBytes = 16 << 20;
// RFC 8216 6.3.3: start no closer to the end of a live playlist.
constexpr int kLiveStartTargetDurations = 3;
// A sliding live playlist at least this long when opened can seek within
// its window: twice what playback keeps from the end, so that there is
// as much to go back to.
constexpr int kLiveSeekableTargetDurations = 6;
// Failed reloads of a live playlist in a row before giving up.
constexpr int kMaxReloadFailures = 3;
// Segments kept behind the one playing (live).
constexpr size_t kKeptSegments = 64;
// Audio and subtitle renditions of a variant read at most, and other
// variants listed.
constexpr size_t kMaxAudioRenditions = 8;
constexpr size_t kMaxSubtitleRenditions = 8;
constexpr size_t kMaxVariants = 16;
// About what the player's queues hold ahead of the clock: a rendition
// enabled while playing starts this much before the read position, so
// that it covers what plays next (what is older is dropped).
constexpr int64_t kReadAhead = 5 * kMicrosPerSecond;
// A variant is played if the estimate is at least this much above its
// bandwidth (in percent), for the times the network slows down.
constexpr int64_t kBandwidthHeadroom = 133;
// Smaller segments measure latency more than bandwidth.
constexpr int64_t kMinMeasuredBytes = 64 << 10;

void DescribeAudioRendition(const MediaRendition& info, StreamInfo* stream) {
  if (!info.language.empty()) {
    stream->language = info.language;
  }
  stream->title = info.name;
  stream->default_track = info.is_default;
  stream->role = info.role;
}

}  // namespace

SegmentedDemuxer::SegmentedDemuxer() = default;

SegmentedDemuxer::~SegmentedDemuxer() {
  for (auto& r : renditions_) {
    r->segment.Close(&transport_);
  }
}

int64_t SegmentedDemuxer::Now() const {
  return clock_.now ? clock_.now() : MonotonicMicros();
}

bool SegmentedDemuxer::LoadPlaylist(std::unique_ptr<DataSource> source,
                                    const std::string& url,
                                    MediaPlaylist* playlist,
                                    std::string* final_url,
                                    std::string* error) {
  if (playlist_source_ && !source) {
    *final_url = url;
    return playlist_source_(url, playlist, error);
  }
  if (!playlist_parser_) {
    *error = url + ": no playlist parser";
    return false;
  }
  std::string text;
  const bool ok =
      source ? transport_.ReadSource(std::move(source), url, kMaxPlaylistBytes,
                                     "playlist", &text, final_url, error)
             : transport_.FetchBytes(url, -1, -1, kMaxPlaylistBytes, "playlist",
                                     &text, final_url, error);
  return ok && playlist_parser_(text, *final_url, playlist, error);
}

bool SegmentedDemuxer::Open(const std::string& url, std::string* error) {
  return Open(nullptr, url, error);
}

bool SegmentedDemuxer::Open(std::unique_ptr<DataSource> source,
                            const std::string& url,
                            std::string* error) {
  MediaPlaylist playlist;
  std::string final_url;
  if (!LoadPlaylist(std::move(source), url, &playlist, &final_url, error)) {
    return false;
  }
  auto main = std::make_unique<Rendition>();
  main->url = url;
  std::vector<MediaRendition> audio;
  std::vector<MediaRendition> subtitles;
  std::vector<MediaVariant> variants;
  int pick = -1;
  if (playlist.master) {
    pick = PickSegmentedVariant(playlist.variants, max_bandwidth_);
    if (pick < 0) {
      *error = playlist.variants.empty()
                   ? "HLS master playlist without variants"
                   : "no HLS variant with H.264, HEVC or AAC";
      return false;
    }
    const MediaVariant& variant = playlist.variants[pick];
    LOGI("variant %d of %zu: %lld bit/s %dx%d %s", pick,
         playlist.variants.size(), static_cast<long long>(variant.bandwidth),
         variant.width, variant.height, variant.codecs.c_str());
    main->url = variant.url;
    for (const MediaRendition& rendition : playlist.renditions) {
      if (rendition.type == MediaRendition::Type::kAudio) {
        audio.push_back(rendition);
      }
      if (rendition.type == MediaRendition::Type::kSubtitles &&
          !variant.subtitles.empty() && rendition.group == variant.subtitles &&
          !rendition.url.empty() && subtitles.size() < kMaxSubtitleRenditions) {
        subtitles.push_back(rendition);
      }
    }
    variants = playlist.variants;
    if (!LoadPlaylist(nullptr, main->url, &playlist, &final_url, error)) {
      return false;
    }
    if (playlist.master) {
      *error = "HLS variant is a master playlist";
      return false;
    }
  }
  renditions_.push_back(std::move(main));
  if (!Start(renditions_[0].get(), playlist, error)) {
    return false;
  }
  int initial_audio_group = -1;
  if (pick >= 0) {
    if (!AddAudioGroup(variants[pick].audio, audio, renditions_[0].get(),
                       &initial_audio_group, error)) {
      return false;
    }
    media_info_.default_audio_stream =
        media_info_.audio_group_defaults[initial_audio_group];
  }
  for (const MediaRendition& info : subtitles) {
    auto r = std::make_unique<Rendition>();
    r->url = info.url;
    r->only = MediaType::kSubtitle;
    MediaPlaylist list;
    std::string why;
    if (!LoadPlaylist(nullptr, r->url, &list, &final_url, &why) ||
        list.master || !Start(r.get(), list, &why)) {
      r->segment.Close(&transport_);
      if (transport_.Failed()) {
        *error = "aborted";
        return false;
      }
      if (refuse_subtitles_) {
        *error = "subtitle rendition \"" + info.name + "\": " + why;
        return false;
      }
      LOGW("subtitle rendition \"%s\": %s", info.name.c_str(),
           list.master ? "a master playlist" : why.c_str());
      continue;
    }
    for (int index : r->streams) {
      StreamInfo& stream = media_info_.streams[index];
      stream.language = info.language;
      stream.title = info.name;
      stream.default_track = info.is_default;
      stream.forced = info.forced;
      stream.role = info.role;
      if ((info.is_default || info.forced) &&
          media_info_.default_subtitle_stream < 0) {
        media_info_.default_subtitle_stream = index;
      }
    }
    renditions_.push_back(std::move(r));
  }
  if (pick >= 0 &&
      !AddVariants(variants, pick, audio, initial_audio_group, error)) {
    return false;
  }
  const Rendition& variant = *renditions_[0];
  media_info_.format_name = format_name_;
  media_info_.seekable = !variant.live;
  if (!variant.live) {
    const Segment& last = variant.segments.back();
    media_info_.duration = last.start + last.duration;
  } else if (!variant.segments.empty()) {
    const int64_t length = variant.segments.back().start +
                           variant.segments.back().duration -
                           variant.segments.front().start;
    media_info_.seekable =
        variant.event ||
        length >= kLiveSeekableTargetDurations * variant.target_duration;
    if (media_info_.seekable) {
      UpdateWindow(variant);
    }
  }
  enabled_.reserve(media_info_.streams.size());
  for (const StreamInfo& stream : media_info_.streams) {
    enabled_.push_back(!stream.deferred);
  }
  need_keyframe_.assign(media_info_.streams.size(), true);
  delivered_.assign(media_info_.streams.size(), kNoTimestamp);
  started_ = true;
  return true;
}

bool SegmentedDemuxer::Start(Rendition* r,
                             const MediaPlaylist& playlist,
                             std::string* error,
                             std::vector<StreamInfo>* probe) {
  r->live = !playlist.ended;
  r->ended = playlist.ended;
  r->event = playlist.event;
  r->target_duration = std::max(playlist.target_duration, kMicrosPerSecond);
  Merge(r, playlist);
  r->last_reload = Now();
  if (r->segments.empty() && (!r->live || probe)) {
    *error = "HLS playlist without segments";
    return false;
  }
  if (r->live && !r->segments.empty()) {
    r->current = LiveStart(*r);
  }
  if (r->live && r->current >= r->segments.size()) {
    DemuxerReadResult result = WaitForSegments(r);
    if (result != DemuxerReadResult::kOk) {
      *error = result == DemuxerReadResult::kError ? error_ : "aborted";
      return false;
    }
  }
  if (!OpenSegment(r, error, probe)) {
    r->segment.Close(&transport_);
    return false;
  }
  if (probe) {
    r->segment.Close(&transport_);
  }
  r->loaded = true;
  for (int index : r->streams) {
    if (r->only == MediaType::kUnknown && r->video < 0 &&
        media_info_.streams[index].type == MediaType::kVideo) {
      r->video = index;
    }
  }
  return true;
}

void SegmentedDemuxer::Load(Rendition* r, const MediaPlaylist& playlist) {
  r->live = !playlist.ended;
  r->ended = playlist.ended;
  r->event = playlist.event;
  r->target_duration = std::max(playlist.target_duration, kMicrosPerSecond);
  Merge(r, playlist);
  r->last_reload = Now();
  r->loaded = true;
  if (r->live) {
    const Rendition& first = *renditions_[0];
    int64_t sequence = first.current < first.segments.size()
                           ? first.segments[first.current].sequence
                       : first.segments.empty()
                           ? -1
                           : first.segments.back().sequence + 1;
    if (r->resume != kNoTimestamp && !first.segments.empty()) {
      const int64_t position =
          r->resume - media_info_.start_time + first.origin;
      sequence = first.segments.front().sequence;
      for (const Segment& segment : first.segments) {
        if (segment.start <= position) {
          sequence = segment.sequence;
        }
      }
    }
    r->current = 0;
    bool found = false;
    for (size_t i = 0; i < r->segments.size() && !found; ++i) {
      if (r->segments[i].sequence == sequence) {
        r->current = i;
        found = true;
      }
    }
    if (!found && !r->segments.empty()) {
      r->current = LiveStart(*r);
    }
    r->resume = kNoTimestamp;
  } else if (r->resume != kNoTimestamp) {
    const int64_t time = r->resume;
    r->resume = kNoTimestamp;
    Position(r, time);
  }
}

bool SegmentedDemuxer::AddAudioGroup(const std::string& group,
                                     const std::vector<MediaRendition>& audio,
                                     const Rendition* muxed,
                                     int* group_index,
                                     std::string* error) {
  *group_index = static_cast<int>(media_info_.audio_group_defaults.size());
  int default_audio = -1;
  bool default_is_tagged = false;
  auto describe = [&](int index, const MediaRendition* info) {
    StreamInfo& stream = media_info_.streams[index];
    stream.audio_group = *group_index;
    if (info) {
      DescribeAudioRendition(*info, &stream);
    }
    const bool tagged = info && info->is_default;
    if (default_audio < 0 || (tagged && !default_is_tagged)) {
      default_audio = index;
      default_is_tagged = tagged;
    }
  };
  if (muxed) {
    const auto in_band = std::find_if(
        audio.begin(), audio.end(), [&](const MediaRendition& info) {
          return !group.empty() && info.group == group && info.url.empty();
        });
    for (int index : muxed->streams) {
      if (media_info_.streams[index].type == MediaType::kAudio) {
        describe(index, default_audio < 0 && in_band != audio.end() ? &*in_band
                                                                    : nullptr);
      }
    }
  }
  size_t count = 0;
  for (const MediaRendition& info : audio) {
    if (group.empty() || info.group != group || info.url.empty()) {
      continue;
    }
    if (count++ == kMaxAudioRenditions) {
      break;
    }
    auto r = std::make_unique<Rendition>();
    r->url = info.url;
    r->only = MediaType::kAudio;
    if (muxed != renditions_[0].get()) {
      StreamInfo track;
      track.index = static_cast<int>(media_info_.streams.size());
      track.type = MediaType::kAudio;
      track.audio.codec_name = "unknown";
      track.deferred = true;
      r->streams.push_back(track.index);
      media_info_.streams.push_back(std::move(track));
      describe(r->streams.front(), &info);
      renditions_.push_back(std::move(r));
      continue;
    }
    MediaPlaylist list;
    std::string final_url;
    std::string why;
    const bool opened =
        LoadPlaylist(nullptr, r->url, &list, &final_url, &why) &&
        !list.master && Start(r.get(), list, &why);
    if (transport_.Failed()) {
      *error = "aborted";
      return false;
    }
    if (!opened) {
      LOGW("audio rendition \"%s\": %s", info.name.c_str(),
           list.master ? "a master playlist" : why.c_str());
      continue;
    }
    LOGI("audio rendition \"%s\" (%s)%s", info.name.c_str(),
         info.language.c_str(), info.is_default ? ", default" : "");
    for (int index : r->streams) {
      describe(index, &info);
    }
    renditions_.push_back(std::move(r));
  }
  media_info_.audio_group_defaults.push_back(default_audio);
  return true;
}

bool SegmentedDemuxer::ConfigureStream(int stream) {
  if (transport_.Failed()) {
    return false;
  }
  StreamInfo& track = media_info_.streams[stream];
  if (!track.deferred) {
    return true;
  }
  const auto it = std::find_if(
      renditions_.begin(), renditions_.end(), [stream](const auto& r) {
        return !r->streams.empty() && r->streams.front() == stream;
      });
  if (it == renditions_.end()) {
    return false;
  }
  auto prepared = std::make_unique<Rendition>();
  const Rendition& old = **it;
  prepared->url = old.url;
  prepared->only = old.only;
  prepared->streams = old.streams;
  prepared->video = old.video;
  prepared->variant = old.variant;
  MediaPlaylist playlist;
  std::vector<StreamInfo> formats;
  std::string final_url, why;
  if (!LoadPlaylist(nullptr, prepared->url, &playlist, &final_url, &why) ||
      playlist.master || !Start(prepared.get(), playlist, &why, &formats)) {
    if (!transport_.Failed()) {
      LOGW("rendition %s: %s", prepared->url.c_str(),
           playlist.master ? "a master playlist" : why.c_str());
    }
    return false;
  }
  auto found = std::find_if(
      formats.begin(), formats.end(),
      [&](const StreamInfo& info) { return info.type == track.type; });
  if (found == formats.end() || transport_.Failed()) {
    return false;
  }
  track.deferred = false;
  if (track.type == MediaType::kAudio) {
    track.audio = std::move(found->audio);
    track.bitrate = found->bitrate;
    track.duration = found->duration;
  } else {
    track.video = std::move(found->video);
    track.duration = found->duration;
    AddMuxedAudio(prepared.get(), track.audio_group, old.muxed_audio, &formats);
  }
  *it = std::move(prepared);
  return true;
}

void SegmentedDemuxer::AddMuxedAudio(
    Rendition* r,
    int group,
    const std::optional<MediaRendition>& declared,
    std::vector<StreamInfo>* formats) {
  int& fallback = media_info_.audio_group_defaults[group];
  for (StreamInfo& info : *formats) {
    if (info.type != MediaType::kAudio) {
      continue;
    }
    const bool first = !r->own_audio;
    if (first && declared) {
      DescribeAudioRendition(*declared, &info);
    }
    info.index = static_cast<int>(media_info_.streams.size());
    info.audio_group = group;
    if (first && (fallback < 0 || (declared && declared->is_default) ||
                  !media_info_.streams[fallback].default_track)) {
      fallback = info.index;
    }
    r->own_audio = true;
    r->streams.push_back(info.index);
    media_info_.streams.push_back(std::move(info));
  }
  enabled_.resize(media_info_.streams.size(), false);
  need_keyframe_.resize(media_info_.streams.size(), true);
  delivered_.resize(media_info_.streams.size(), kNoTimestamp);
}

int SegmentedDemuxer::VariantIndex(const MediaVariant& variant) const {
  const auto known = std::find_if(
      variant_keys_.begin(), variant_keys_.end(), [&](const auto& key) {
        return key.first == variant.url && key.second == variant.audio;
      });
  return known == variant_keys_.end()
             ? -1
             : static_cast<int>(known - variant_keys_.begin());
}

bool SegmentedDemuxer::AddVariants(const std::vector<MediaVariant>& variants,
                                   int pick,
                                   const std::vector<MediaRendition>& audio,
                                   int initial_group,
                                   std::string* error) {
  Rendition& first = *renditions_[0];
  if (first.video < 0) {
    return true;
  }
  const VideoCodec played = media_info_.streams[first.video].video.codec;
  const MediaVariant& initial = variants[pick];
  media_info_.streams[first.video].audio_group = initial_group;
  std::vector<int> muxed_audio;
  for (int index : first.streams) {
    if (media_info_.streams[index].type == MediaType::kAudio) {
      muxed_audio.push_back(index);
    }
  }
  auto describe = [](const MediaVariant& variant) {
    char title[64];
    if (variant.width > 0 && variant.height > 0) {
      snprintf(title, sizeof(title), "%dx%d, %lld kbit/s", variant.width,
               variant.height,
               static_cast<long long>(variant.bandwidth / 1000));
    } else {
      snprintf(title, sizeof(title), "%lld kbit/s",
               static_cast<long long>(variant.bandwidth / 1000));
    }
    return std::string(title);
  };
  media_info_.streams[first.video].title = describe(variants[pick]);
  media_info_.streams[first.video].bitrate = variants[pick].bandwidth;
  const VideoCodec codec_played = played;
  auto codec_of = [codec_played](const MediaVariant& variant) {
    const std::string& codecs = variant.codecs;
    if (codecs.empty()) {
      return codec_played;
    }
    return codecs.find("avc1") != std::string::npos ||
                   codecs.find("avc3") != std::string::npos
               ? VideoCodec::kH264
           : codecs.find("hvc1") != std::string::npos ||
                   codecs.find("hev1") != std::string::npos
               ? VideoCodec::kHEVC
               : VideoCodec::kUnknown;
  };
  for (const MediaVariant& variant : variants) {
    if (SegmentedCodecsDecodable(variant.codecs) &&
        codec_of(variant) == codec_played &&
        variant.audio == variants[pick].audio &&
        std::none_of(ladder_.begin(), ladder_.end(),
                     [&variant](const MediaVariant& known) {
                       return known.url == variant.url;
                     })) {
      ladder_.push_back(variant);
    }
  }
  std::stable_sort(ladder_.begin(), ladder_.end(),
                   [](const MediaVariant& a, const MediaVariant& b) {
                     return a.bandwidth < b.bandwidth;
                   });
  for (size_t i = 0; i < ladder_.size(); ++i) {
    if (ladder_[i].url == variants[pick].url) {
      rung_ = i;
    }
  }
  std::map<std::string, int> audio_groups;
  std::set<std::pair<std::string_view, std::string_view>> seen;
  size_t others = 0;
  for (const MediaVariant& variant : variants) {
    const bool shares_audio = variant.audio == initial.audio;
    const bool is_first = shares_audio && variant.url == initial.url;
    if (!SegmentedCodecsDecodable(variant.codecs)) {
      continue;
    }
    const VideoCodec codec = codec_of(variant);
    if (codec == VideoCodec::kUnknown ||
        !seen.emplace(variant.url, variant.audio).second) {
      continue;
    }
    const bool adaptive =
        shares_audio && std::any_of(ladder_.begin(), ladder_.end(),
                                    [&variant](const MediaVariant& rung) {
                                      return rung.url == variant.url;
                                    });
    const bool add_track = !is_first && others < kMaxVariants;
    if (!is_first && !add_track && !adaptive) {
      continue;
    }
    Rendition* rendition = &first;
    if (add_track) {
      ++others;
      auto r = std::make_unique<Rendition>();
      r->url = variant.url;
      int group = initial_group;
      bool probe_variant = false;
      if (!shares_audio) {
        const auto muxed = std::find_if(
            audio.begin(), audio.end(), [&](const MediaRendition& info) {
              return info.group == variant.audio && info.url.empty();
            });
        probe_variant = variant.audio.empty() || muxed != audio.end();
        if (probe_variant) {
          if (muxed != audio.end()) {
            r->muxed_audio = *muxed;
          }
          if (!AddAudioGroup(variant.audio, audio, r.get(), &group, error)) {
            return false;
          }
        } else {
          auto [it, inserted] = audio_groups.try_emplace(variant.audio, -1);
          if (inserted && !AddAudioGroup(variant.audio, audio, nullptr,
                                         &it->second, error)) {
            return false;
          }
          group = it->second;
          if (media_info_.audio_group_defaults[group] < 0) {
            continue;
          }
        }
      }
      StreamInfo video;
      video.index = static_cast<int>(media_info_.streams.size());
      video.type = MediaType::kVideo;
      video.video.codec = codec;
      video.video.codec_name = VideoCodecName(codec);
      video.video.width = variant.width;
      video.video.height = variant.height;
      video.title = describe(variant);
      video.bitrate = variant.bandwidth;
      video.audio_group = group;
      video.deferred = probe_variant;
      r->video = video.index;
      r->streams.push_back(video.index);
      media_info_.streams.push_back(std::move(video));
      if (shares_audio) {
        r->streams.insert(r->streams.end(), muxed_audio.begin(),
                          muxed_audio.end());
      }
      rendition = r.get();
      renditions_.push_back(std::move(r));
    }
    VariantInfo info;
    info.bandwidth = variant.bandwidth;
    info.width = variant.width;
    info.height = variant.height;
    info.frame_rate = variant.frame_rate;
    info.codecs = variant.codecs;
    info.adaptive = adaptive;
    info.stream = adaptive ? first.video : rendition->video;
    if (is_first || add_track) {
      rendition->variant = static_cast<int>(variants_.size());
    }
    variants_.push_back(std::move(info));
    variant_keys_.emplace_back(variant.url, variant.audio);
  }
  return true;
}

void SegmentedDemuxer::SetVariantPolicy(int pinned, int64_t max_bandwidth) {
  pinned_ = pinned;
  max_bandwidth_ = std::max<int64_t>(max_bandwidth, 0);
}

bool SegmentedDemuxer::live_window(LiveWindow* window) const {
  std::lock_guard<std::mutex> lock(window_mutex_);
  if (has_window_) {
    *window = window_;
  }
  return has_window_;
}

size_t SegmentedDemuxer::LiveStart(const Rendition& r) const {
  if (r.segments.empty()) {
    return 0;
  }
  const Segment& last = r.segments.back();
  const int64_t end = last.start + last.duration;
  for (size_t i = r.segments.size(); i-- > 0;) {
    if (end - r.segments[i].start >=
        kLiveStartTargetDurations * r.target_duration) {
      return i;
    }
  }
  return 0;
}

void SegmentedDemuxer::UpdateWindow(const Rendition& r) {
  if (!media_info_.seekable || !r.live || r.segments.empty()) {
    return;
  }
  size_t first = r.segments.size() - 1;
  for (size_t i = r.segments.size(); i-- > 0;) {
    if (r.segments[i].sequence >= r.listed_from) {
      first = i;
    }
  }
  const Segment& last = r.segments.back();
  LiveWindow window;
  window.start = r.segments[first].start - r.origin;
  window.end = last.start + last.duration - r.origin;
  window.edge =
      std::max(r.segments[LiveStart(r)].start - r.origin, window.start);
  window.updated = MonotonicMicros();
  window.sliding = !r.event;
  window.moving = !r.ended;
  std::lock_guard<std::mutex> lock(window_mutex_);
  window_ = window;
  has_window_ = true;
}

void SegmentedDemuxer::ReloadForSeek() {
  for (auto& r : renditions_) {
    if (!r->loaded || !r->live || r->ended ||
        (r.get() != renditions_[0].get() && !Enabled(*r))) {
      continue;
    }
    MediaPlaylist playlist;
    std::string final_url;
    std::string error;
    r->last_reload = Now();
    if (!LoadPlaylist(nullptr, r->url, &playlist, &final_url, &error) ||
        playlist.master) {
      LOGW("playlist reload for the seek failed: %s", error.c_str());
      continue;
    }
    r->last_reload_changed = Merge(r.get(), playlist);
    r->ended = playlist.ended;
  }
  UpdateWindow(*renditions_[0]);
}

bool SegmentedDemuxer::Merge(Rendition* r, const MediaPlaylist& playlist) {
  std::vector<Segment>& segments = r->segments;
  bool added = false;
  if (!playlist.segments.empty()) {
    r->listed_from = playlist.segments.front().sequence;
  }
  for (const MediaSegment& segment : playlist.segments) {
    if (!segments.empty() && segment.sequence <= segments.back().sequence) {
      continue;
    }
    Segment entry;
    static_cast<MediaSegment&>(entry) = segment;
    if (!segments.empty()) {
      entry.start = segments.back().start + segments.back().duration;
    }
    segments.push_back(std::move(entry));
    added = true;
  }
  if (!playlist.segments.empty() && r->current < segments.size() &&
      segments[r->current].sequence < playlist.segments.front().sequence &&
      !r->segment.is_open()) {
    while (r->current + 1 < segments.size() &&
           segments[r->current].sequence < playlist.segments.front().sequence) {
      ++r->current;
    }
    LOGW("fell behind the live playlist; skipping to segment %lld",
         static_cast<long long>(segments[r->current].sequence));
  }
  if (r->current > 2 * kKeptSegments) {
    const size_t drop = r->current - kKeptSegments;
    segments.erase(segments.begin(),
                   segments.begin() + static_cast<ptrdiff_t>(drop));
    r->current -= drop;
  }
  return added;
}

bool SegmentedDemuxer::Measure(int64_t rate, int64_t bytes) {
  if (rate <= 0 || bytes < kMinMeasuredBytes) {
    return false;
  }
  estimate_ = estimate_ > 0 ? (estimate_ + rate) / 2 : rate;
  return true;
}

size_t SegmentedDemuxer::AffordedRung(const Rendition& r) const {
  if (ladder_.empty() || r.video < 0 || !enabled_[r.video]) {
    return rung_;
  }
  const int pinned = pinned_;
  if (pinned >= 0 && pinned < static_cast<int>(variant_keys_.size())) {
    for (size_t i = 0; i < ladder_.size(); ++i) {
      if (ladder_[i].url == variant_keys_[pinned].first) {
        return i;
      }
    }
  }
  if (ladder_.size() < 2) {
    return rung_;
  }
  const int64_t cap = max_bandwidth_;
  size_t top = 0;
  for (size_t i = 1; i < ladder_.size(); ++i) {
    if (cap <= 0 || ladder_[i].bandwidth <= cap) {
      top = i;
    }
  }
  if (estimate_ <= 0) {
    return std::min(rung_, top);
  }
  size_t want = 0;
  for (size_t i = 1; i <= top; ++i) {
    if (ladder_[i].bandwidth * kBandwidthHeadroom <= estimate_ * 100) {
      want = i;
    }
  }
  return want;
}

void SegmentedDemuxer::Adapt(Rendition* r) {
  if (r->current >= r->segments.size()) {
    return;
  }
  const size_t want = AffordedRung(*r);
  if (want == rung_) {
    return;
  }
  const MediaVariant& variant = ladder_[want];
  MediaPlaylist playlist;
  std::string final_url;
  std::string error;
  if (!LoadPlaylist(nullptr, variant.url, &playlist, &final_url, &error) ||
      playlist.master || playlist.segments.empty()) {
    LOGW("variant %s: %s", variant.url.c_str(),
         error.empty() ? "empty media playlist" : error.c_str());
    ladder_.erase(ladder_.begin() + static_cast<ptrdiff_t>(want));
    if (want < rung_) {
      --rung_;
    }
    return;
  }
  Rendition next;
  Merge(&next, playlist);
  const Segment& from = r->segments[r->current];
  size_t index = next.segments.size();
  for (size_t i = 0; i < next.segments.size(); ++i) {
    const Segment& segment = next.segments[i];
    if (r->live ? segment.sequence == from.sequence
                : segment.start <= from.start + from.duration / 2) {
      index = i;
    }
  }
  if (index == next.segments.size()) {
    return;
  }
  const int64_t delta = r->live ? from.start - next.segments[index].start : 0;
  for (Segment& segment : next.segments) {
    segment.start += delta;
  }
  LOGI("variant %s (%lld bit/s): %lld bit/s measured", variant.url.c_str(),
       static_cast<long long>(variant.bandwidth),
       static_cast<long long>(estimate_));
  r->url = variant.url;
  r->variant = VariantIndex(variant);
  r->segments = std::move(next.segments);
  r->current = index;
  r->live = !playlist.ended;
  r->ended = playlist.ended;
  r->event = playlist.event;
  r->listed_from = next.listed_from;
  r->target_duration = std::max(playlist.target_duration, kMicrosPerSecond);
  r->last_reload = Now();
  rung_ = want;
  UpdateWindow(*r);
}

bool SegmentedDemuxer::OpenWebVttSegment(Rendition* r, std::string* error) {
  const Segment& segment = r->segments[r->current];
  const int64_t origin = r->opened ? r->origin : renditions_[0]->origin;
  const auto anchor = offsets_.find(segment.discontinuity);
  const int64_t offset = anchor != offsets_.end() ? anchor->second : 0;
  const int64_t around =
      media_info_.start_time + segment.start - origin - offset;
  if (!r->segment.OpenWebVtt(&transport_, segment, around, error)) {
    return false;
  }
  if (r->streams.empty()) {
    StreamInfo info;
    info.index = static_cast<int>(media_info_.streams.size());
    info.type = MediaType::kSubtitle;
    info.subtitle.codec_name = "webvtt";
    info.subtitle.text = true;
    media_info_.streams.push_back(info);
    r->streams.push_back(info.index);
  }
  r->stream_map = {r->streams[0]};
  r->origin = origin;
  r->opened = true;
  r->offset = offset;
  return true;
}

bool SegmentedDemuxer::OpenSegment(Rendition* r,
                                   std::string* error,
                                   std::vector<StreamInfo>* probe) {
  const Segment& segment = r->segments[r->current];
  if (r->only == MediaType::kSubtitle && !segment.initialization) {
    return OpenWebVttSegment(r, error);
  }
  const auto anchor = offsets_.find(segment.discontinuity);
  const int64_t unwrap_around =
      anchor == offsets_.end() || !r->opened
          ? kNoTimestamp
          : media_info_.start_time + segment.start - r->origin - anchor->second;
  std::vector<std::pair<StreamInfo, int64_t>> streams;
  bool is_mp4 = false;
  int64_t loaded_bytes = 0;
  int64_t loaded_rate = -1;
  if (!r->segment.OpenMedia(
          &transport_, segment, probe != nullptr, unwrap_around,
          [this, r] {
            if (!r->segment.ahead()) {
              Prefetch(r);
            }
          },
          &streams, &is_mp4, error, &loaded_bytes, &loaded_rate)) {
    return false;
  }
  if (r == renditions_[0].get() && loaded_bytes > 0) {
    Measure(loaded_rate, loaded_bytes);
  }
  if (probe || r->streams.empty()) {
    for (const auto& [info, first_pts] : streams) {
      if (r->only != MediaType::kUnknown && info.type != r->only) {
        continue;
      }
      StreamInfo track = info;
      if (is_mp4 && info.type == MediaType::kVideo &&
          (info.video.codec == VideoCodec::kH264 ||
           info.video.codec == VideoCodec::kHEVC)) {
        track.video.extradata.clear();
      }
      if (probe) {
        probe->push_back(std::move(track));
        continue;
      }
      const int index = static_cast<int>(media_info_.streams.size());
      track.index = index;
      media_info_.streams.push_back(std::move(track));
      r->streams.push_back(index);
      if (info.type == MediaType::kVideo &&
          media_info_.default_video_stream < 0) {
        media_info_.default_video_stream = index;
      }
      if (info.type == MediaType::kAudio &&
          media_info_.default_audio_stream < 0 && renditions_[0].get() == r) {
        media_info_.default_audio_stream = index;
      }
    }
    if (probe) {
      return true;
    }
    if (r->streams.empty()) {
      *error = "no H.264, HEVC or audio stream in the HLS segment";
      return false;
    }
  }
  r->stream_map.clear();
  int64_t start = kNoTimestamp;
  for (size_t i = 0; i < streams.size(); ++i) {
    const StreamInfo& stream = streams[i].first;
    int ordinal = 0;
    for (size_t k = 0; k < i; ++k) {
      if (streams[k].first.type == stream.type) {
        ++ordinal;
      }
    }
    int index = -1;
    for (int candidate : r->streams) {
      if (media_info_.streams[candidate].type == stream.type &&
          ordinal-- == 0) {
        index = candidate;
        break;
      }
    }
    r->stream_map.push_back(index);
    if (is_mp4 && index >= 0 && stream.type == MediaType::kVideo) {
      r->segment.ConfigureAnnexB(static_cast<int>(i), stream.video);
    }
    const int64_t first_pts = streams[i].second;
    if (index >= 0 && first_pts != kNoTimestamp &&
        (start == kNoTimestamp || first_pts < start)) {
      start = first_pts;
    }
  }
  if (anchor == offsets_.end()) {
    if (start == kNoTimestamp) {
      start = 0;
    }
    if (offsets_.empty()) {
      const int64_t into = segment.start - r->segments.front().start;
      media_info_.start_time = start - into;
      media_info_.start_position = into;
      r->origin = r->segments.front().start;
    } else if (!r->opened) {
      r->origin = segment.start;
    }
    r->offset = media_info_.start_time + segment.start - r->origin - start;
    offsets_[segment.discontinuity] = r->offset;
  } else {
    r->offset = anchor->second;
    if (!r->opened) {
      r->origin = segment.start;
      if (start != kNoTimestamp) {
        r->origin -= start + r->offset - media_info_.start_time;
      }
    }
  }
  r->opened = true;
  return true;
}

void SegmentedDemuxer::Prefetch(Rendition* r) {
  if (r == renditions_[0].get() && r->segment.streamed() &&
      r->segment.has_source() && !r->segment.measured()) {
    r->segment.set_measured(Measure(r->segment.source_transfer_rate(),
                                    r->segment.streamed_bytes()));
    if (!r->segment.measured() && started_ && ladder_.size() >= 2 &&
        r->segment.source_transfer_rate() > 0) {
      r->segment.set_ahead(true);
      return;
    }
  }
  if (!started_) {
    return;
  }
  r->segment.set_ahead(true);
  if (r->only == MediaType::kSubtitle || r->current + 1 >= r->segments.size() ||
      (r == renditions_[0].get() && AffordedRung(*r) != rung_)) {
    return;
  }
  r->segment.PrefetchNext(&transport_, r->segments[r->current],
                          r->segments[r->current + 1]);
}

DemuxerReadResult SegmentedDemuxer::WaitForSegments(Rendition* r) {
  while (r->current >= r->segments.size()) {
    if (r->ended) {
      return DemuxerReadResult::kEndOfStream;
    }
    const int64_t due =
        r->last_reload +
        (r->last_reload_changed ? r->target_duration : r->target_duration / 2);
    if (clock_.wait) {
      if (!clock_.wait(due)) {
        return DemuxerReadResult::kAborted;
      }
    } else {
      transport_.WaitFor(due - Now());
    }
    if (transport_.aborted() || transport_.interrupted()) {
      return DemuxerReadResult::kAborted;
    }
    MediaPlaylist playlist;
    std::string final_url;
    std::string error;
    r->last_reload = Now();
    if (!LoadPlaylist(nullptr, r->url, &playlist, &final_url, &error) ||
        playlist.master) {
      if (transport_.Failed()) {
        return DemuxerReadResult::kAborted;
      }
      LOGW("playlist reload failed: %s", error.c_str());
      if (++r->reload_failures >= kMaxReloadFailures) {
        error_ =
            error.empty() ? "live playlist became a master playlist" : error;
        return DemuxerReadResult::kError;
      }
      r->last_reload_changed = false;
      continue;
    }
    r->reload_failures = 0;
    r->last_reload_changed = Merge(r, playlist);
    if (playlist.ended) {
      r->ended = true;
    }
    if (r == renditions_[0].get()) {
      UpdateWindow(*r);
    }
  }
  return DemuxerReadResult::kOk;
}

bool SegmentedDemuxer::Enabled(const Rendition& r) const {
  if (r.video >= 0 && !enabled_[r.video]) {
    if ((&r != renditions_[0].get() && !r.own_audio) ||
        std::any_of(renditions_.begin(), renditions_.end(),
                    [this](const std::unique_ptr<Rendition>& other) {
                      return other->video >= 0 && enabled_[other->video];
                    })) {
      return false;
    }
  }
  return std::any_of(r.streams.begin(), r.streams.end(),
                     [this](int index) { return enabled_[index]; });
}

void SegmentedDemuxer::Position(Rendition* r, int64_t time) {
  if (!r->loaded) {
    r->resume = time;
    r->has_next = false;
    r->at_end = false;
    return;
  }
  const int64_t position = time - media_info_.start_time + r->origin;
  size_t index = 0;
  for (size_t i = 0; i < r->segments.size(); ++i) {
    if (r->segments[i].start <= position) {
      index = i;
    }
  }
  r->segment.Close(&transport_);
  r->current = index;
  r->has_next = false;
  r->at_end = false;
}

void SegmentedDemuxer::SetEnabledStreams(
    const std::vector<int>& stream_indices) {
  std::vector<bool> was;
  was.reserve(renditions_.size());
  for (const auto& r : renditions_) {
    was.push_back(Enabled(*r));
  }
  std::fill(enabled_.begin(), enabled_.end(), false);
  for (int index : stream_indices) {
    if (index >= 0 && index < static_cast<int>(enabled_.size()) &&
        !media_info_.streams[index].deferred) {
      enabled_[index] = true;
    }
  }
  for (size_t i = 0; i < renditions_.size(); ++i) {
    Rendition* r = renditions_[i].get();
    if (was[i] && !Enabled(*r)) {
      r->segment.Close(&transport_);
      r->has_next = false;
    } else if (!was[i] && Enabled(*r) && last_dts_ != kNoTimestamp) {
      Position(r, last_dts_ - kReadAhead);
      r->skip_until = delivered_;
      for (int index : r->streams) {
        need_keyframe_[index] = true;
      }
    }
  }
}

DemuxerReadResult SegmentedDemuxer::ReadFrom(Rendition* r,
                                             EncodedPacket* packet) {
  for (;;) {
    if (transport_.aborted() || transport_.interrupted()) {
      return DemuxerReadResult::kAborted;
    }
    if (!r->loaded) {
      MediaPlaylist playlist;
      std::string final_url;
      std::string error;
      if (!LoadPlaylist(nullptr, r->url, &playlist, &final_url, &error) ||
          playlist.master) {
        if (transport_.Failed()) {
          return DemuxerReadResult::kAborted;
        }
        error_ = playlist.master ? "HLS variant is a master playlist" : error;
        LOGE("%s", error_.c_str());
        return DemuxerReadResult::kError;
      }
      LOGI("variant %s", r->url.c_str());
      Load(r, playlist);
      continue;
    }
    if (!r->segment.is_open()) {
      if (r->current >= r->segments.size()) {
        if (!r->live) {
          return DemuxerReadResult::kEndOfStream;
        }
        DemuxerReadResult result = WaitForSegments(r);
        if (result != DemuxerReadResult::kOk) {
          return result;
        }
        continue;
      }
      if (r == renditions_[0].get()) {
        Adapt(r);
      }
      std::string error;
      if (!OpenSegment(r, &error)) {
        const bool failed = transport_.Failed();
        r->segment.Close(&transport_);
        if (failed) {
          return DemuxerReadResult::kAborted;
        }
        error_ = error;
        LOGE("%s", error_.c_str());
        return DemuxerReadResult::kError;
      }
    }
    std::string error;
    const DemuxerReadResult result = r->segment.ReadPacket(
        &transport_, r->segments[r->current], [this, r] { Prefetch(r); },
        packet, &error);
    if (result == DemuxerReadResult::kAborted) {
      return result;
    }
    if (result == DemuxerReadResult::kError) {
      error_ = error;
      LOGE("%s", error_.c_str());
      return result;
    }
    if (result != DemuxerReadResult::kOk) {
      if (r == renditions_[0].get() && r->segment.streamed() &&
          r->segment.has_source() && !r->segment.measured()) {
        Measure(r->segment.source_transfer_rate(), r->segment.streamed_bytes());
      }
      if (r->current + 1 < r->segments.size() &&
          !(r == renditions_[0].get() && AffordedRung(*r) != rung_)) {
        r->segment.KeepRangeSourceAsPrefetch(
            &transport_, r->segments[r->current], r->segments[r->current + 1]);
      }
      r->segment.Close(&transport_, true);
      ++r->current;
      continue;
    }
    const int source_index = packet->stream_index;
    if (source_index < 0 ||
        source_index >= static_cast<int>(r->stream_map.size())) {
      continue;
    }
    const int index = r->stream_map[source_index];
    if (index < 0 || !enabled_[index]) {
      continue;
    }
    if (media_info_.streams[index].type == MediaType::kVideo) {
      if (need_keyframe_[index] && !packet->keyframe) {
        continue;
      }
      need_keyframe_[index] = false;
    }
    r->segment.MaybeConvertToAnnexB(source_index, packet);
    packet->stream_index = index;
    packet->pts += r->offset;
    packet->dts += r->offset;
    return DemuxerReadResult::kOk;
  }
}

DemuxerReadResult SegmentedDemuxer::Read(EncodedPacket* packet) {
  for (;;) {
    if (transport_.aborted() || transport_.interrupted()) {
      return DemuxerReadResult::kAborted;
    }
    Rendition* pick = nullptr;
    for (auto& r : renditions_) {
      if (!Enabled(*r) || r->at_end) {
        continue;
      }
      if (!r->has_next && r->only == MediaType::kSubtitle &&
          !r->segment.text_open() && !r->segment.has_mp4() && r->loaded &&
          r->current < r->segments.size() && last_dts_ != kNoTimestamp &&
          media_info_.start_time + r->segments[r->current].start - r->origin >
              last_dts_ + kReadAhead) {
        continue;
      }
      if (!r->has_next) {
        DemuxerReadResult result = ReadFrom(r.get(), &r->next);
        if (result == DemuxerReadResult::kEndOfStream) {
          r->at_end = true;
          continue;
        }
        if (result != DemuxerReadResult::kOk) {
          return result;
        }
        r->has_next = true;
        r->next_variant = r->variant;
      }
      if (!pick || r->next.dts < pick->next.dts) {
        pick = r.get();
      }
    }
    if (!pick) {
      return DemuxerReadResult::kEndOfStream;
    }
    pick->has_next = false;
    const int index = pick->next.stream_index;
    if (!enabled_[index]) {
      continue;
    }
    if (!pick->skip_until.empty() && pick->skip_until[index] != kNoTimestamp &&
        pick->next.dts <= pick->skip_until[index]) {
      continue;
    }
    if (index == pick->video) {
      current_variant_ = pick->next_variant;
    }
    *packet = std::move(pick->next);
    last_dts_ = packet->dts;
    delivered_[index] = packet->dts;
    return DemuxerReadResult::kOk;
  }
}

void SegmentedDemuxer::ClearInterrupt() {
  transport_.ClearInterrupt([this] {
    for (const auto& r : renditions_) {
      r->segment.ClearInterrupt();
    }
  });
}

bool SegmentedDemuxer::Seek(int64_t time) {
  ClearInterrupt();
  if (transport_.aborted()) {
    return false;
  }
  if (!media_info_.seekable) {
    return false;
  }
  if (renditions_[0]->live) {
    ReloadForSeek();
    if (transport_.aborted() || transport_.interrupted()) {
      return false;
    }
    LiveWindow window;
    if (live_window(&window)) {
      time = std::clamp(time, media_info_.start_time + window.start,
                        media_info_.start_time + window.end);
    }
  }
  for (auto& r : renditions_) {
    Position(r.get(), time);
  }
  last_dts_ = kNoTimestamp;
  std::fill(delivered_.begin(), delivered_.end(), kNoTimestamp);
  for (auto& r : renditions_) {
    r->skip_until.clear();
  }
  std::fill(need_keyframe_.begin(), need_keyframe_.end(), true);
  return true;
}

void SegmentedDemuxer::Interrupt() {
  transport_.Interrupt();
}

void SegmentedDemuxer::Abort() {
  transport_.Abort();
}

}  // namespace lychee
