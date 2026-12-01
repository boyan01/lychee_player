#define LOG_TAG "player"

#include "pipeline/player/player_stats.h"

#include <algorithm>

#include "base/log.h"

namespace lychee {

namespace {

long long Millis(int64_t micros) {
  return static_cast<long long>(micros / kMicrosPerMilli);
}

}  // namespace

void PlayerStatsTracker::ResetForOpen(int64_t now_monotonic) {
  log_at_ = kNoTimestamp;
  logged_ = PlayerStats();
  retired_rendered_ = 0;
  retired_dropped_ = 0;
  retired_decoded_ = 0;
  open_time_ = now_monotonic;
  startup_time_ = 0;
  rebuffer_start_ = kNoTimestamp;
  rebuffer_count_ = 0;
  rebuffer_time_ = 0;
  seek_request_time_ = kNoTimestamp;
  seek_count_ = 0;
  last_seek_time_ = 0;
}

void PlayerStatsTracker::OnReady(int64_t now_monotonic) {
  if (startup_time_ != 0 || open_time_ == kNoTimestamp) {
    return;
  }
  startup_time_ = std::max<int64_t>(now_monotonic - open_time_, 1);
  LOGI("ready %lld ms after the open", Millis(startup_time_));
}

void PlayerStatsTracker::StartRebuffer(int64_t now_monotonic) {
  rebuffer_count_++;
  rebuffer_start_ = now_monotonic;
}

void PlayerStatsTracker::EndRebuffer(int64_t now_monotonic) {
  if (rebuffer_start_ == kNoTimestamp) {
    return;
  }
  const int64_t duration = now_monotonic - rebuffer_start_;
  rebuffer_time_ += duration;
  rebuffer_start_ = kNoTimestamp;
  LOGI("rebuffered for %lld ms", Millis(duration));
}

void PlayerStatsTracker::OnSeekRequested(int64_t now_monotonic) {
  seek_request_time_ = now_monotonic;
}

void PlayerStatsTracker::OnSeekCompleted(int64_t now_monotonic,
                                         int64_t target_us) {
  seek_count_++;
  if (seek_request_time_ != kNoTimestamp) {
    last_seek_time_ = now_monotonic - seek_request_time_;
  }
  LOGI("seek to %lld us done in %lld ms", static_cast<long long>(target_us),
       Millis(last_seek_time_));
}

void PlayerStatsTracker::RetireVideo(int64_t rendered,
                                     int64_t dropped,
                                     int64_t decoded) {
  retired_rendered_ += rendered;
  retired_dropped_ += dropped;
  retired_decoded_ += decoded;
}

void PlayerStatsTracker::Fill(int64_t now_monotonic, PlayerStats* stats) const {
  stats->frames_rendered += retired_rendered_;
  stats->frames_dropped += retired_dropped_;
  stats->frames_decoded += retired_decoded_;
  stats->startup_time = startup_time_;
  stats->rebuffer_count = rebuffer_count_;
  stats->rebuffer_time = rebuffer_time_;
  if (rebuffer_start_ != kNoTimestamp) {
    stats->rebuffer_time += now_monotonic - rebuffer_start_;
  }
  stats->seek_count = seek_count_;
  stats->last_seek_time = last_seek_time_;
}

void PlayerStatsTracker::LogCloseSummary(int64_t now_monotonic,
                                         const PlayerStats& stats) const {
  const int64_t elapsed =
      open_time_ != kNoTimestamp ? now_monotonic - open_time_ : 0;
  LOGI(
      "closed after %lld ms: video %lld decoded, %lld rendered, %lld "
      "dropped; read video %lld kB, audio %lld kB; startup %lld ms; "
      "%lld rebuffers, %lld ms; %lld seeks",
      Millis(elapsed), static_cast<long long>(stats.frames_decoded),
      static_cast<long long>(stats.frames_rendered),
      static_cast<long long>(stats.frames_dropped),
      static_cast<long long>(stats.video_bytes_read / 1000),
      static_cast<long long>(stats.audio_bytes_read / 1000),
      Millis(stats.startup_time), static_cast<long long>(stats.rebuffer_count),
      Millis(stats.rebuffer_time), static_cast<long long>(stats.seek_count));
}

bool PlayerStatsTracker::ShouldSampleLog(int64_t now, bool active) {
  if (!active) {
    // Paused, ended, or waiting for data: nothing moves. Count the next
    // interval from when playback runs again.
    log_at_ = kNoTimestamp;
    return false;
  }
  return log_at_ == kNoTimestamp || now >= log_at_;
}

void PlayerStatsTracker::RecordLogSample(int64_t now,
                                         bool live,
                                         const PlayerStats& stats) {
  const LogLevel level = live ? LogLevel::kInfo : LogLevel::kDebug;
  if (log_at_ != kNoTimestamp && GetLogLevel() >= level) {
    const PlayerStats& last = logged_;
    const int64_t interval =
        std::max<int64_t>(now - (log_at_ - kLogInterval), 1);
    const double fps =
        static_cast<double>(stats.frames_rendered - last.frames_rendered) *
        kMicrosPerSecond / static_cast<double>(interval);
    const long long video_kbps =
        (stats.video_bytes_read - last.video_bytes_read) * 8 * 1000 / interval;
    const long long audio_kbps =
        (stats.audio_bytes_read - last.audio_bytes_read) * 8 * 1000 / interval;
    if (live) {
      // Tagged as the live demuxer's lines are.
      LogMessage(
          LogLevel::kInfo, "live",
          "video %s%s %.1f fps, %lld dropped, %lld packets dropped, read %lld "
          "kbit/s; audio %s late %lld ms, silence %lld ms, behind %lld ms; "
          "buffered video %lld ms, audio %lld ms",
          stats.video_decoder, stats.hardware ? " hw" : "", fps,
          static_cast<long long>(stats.frames_dropped - last.frames_dropped),
          static_cast<long long>(stats.live_video_packets_dropped -
                                 last.live_video_packets_dropped),
          video_kbps, stats.audio_decoder,
          Millis(stats.live_audio_late - last.live_audio_late),
          Millis(stats.live_audio_silence - last.live_audio_silence),
          Millis(stats.live_audio_behind), Millis(stats.video_buffered),
          Millis(stats.audio_buffered));
    } else {
      LOGD(
          "video %s%s %.1f fps, %lld dropped, decode %.1f ms, offset %.1f "
          "ms, read %lld kbit/s; audio %s read %lld kbit/s, latency %lld ms; "
          "buffered video %lld ms, audio %lld ms; download %lld kbit/s, "
          "variant %lld kbit/s",
          stats.video_decoder, stats.hardware ? " hw" : "", fps,
          static_cast<long long>(stats.frames_dropped - last.frames_dropped),
          static_cast<double>(stats.video_decode_time) / kMicrosPerMilli,
          static_cast<double>(stats.video_offset) / kMicrosPerMilli, video_kbps,
          stats.audio_decoder, audio_kbps, Millis(stats.audio_output_latency),
          Millis(stats.video_buffered), Millis(stats.audio_buffered),
          static_cast<long long>(
              stats.download_rate >= 0 ? stats.download_rate / 1000 : -1),
          static_cast<long long>(stats.variant_bandwidth / 1000));
    }
  }
  logged_ = stats;
  log_at_ = now + kLogInterval;
}

}  // namespace lychee
