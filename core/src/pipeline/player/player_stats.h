#ifndef LYCHEE_PIPELINE_PLAYER_PLAYER_STATS_H_
#define LYCHEE_PIPELINE_PLAYER_PLAYER_STATS_H_

#include <cstdint>

#include "base/time.h"

namespace lychee {

struct PlayerStats {
  const char* video_decoder = "none";
  bool hardware = false;
  int64_t frames_rendered = 0;
  int64_t frames_dropped = 0;
  // Media read ahead of the playback position, per stream.
  int64_t video_buffered = 0;
  int64_t audio_buffered = 0;
  int64_t video_decode_time = 0;
  const char* audio_decoder = "none";
  // Live input only; lychee_stats has their meaning.
  int64_t live_video_packets_dropped = 0;
  int64_t live_audio_late = 0;
  int64_t live_audio_silence = 0;
  int64_t live_audio_behind = 0;
  // Since the open; lychee_stats has their meaning.
  int64_t frames_decoded = 0;
  int64_t video_bytes_read = 0;
  int64_t audio_bytes_read = 0;
  int64_t download_rate = -1;
  int64_t startup_time = 0;
  int64_t rebuffer_count = 0;
  int64_t rebuffer_time = 0;
  int64_t seek_count = 0;
  int64_t last_seek_time = 0;
  int64_t video_offset = 0;
  int audio_output_sample_rate = 0;
  int audio_output_channels = 0;
  int64_t audio_output_latency = 0;
  int64_t variant_bandwidth = 0;
  double video_frame_rate = 0;
  int video_color_transfer = 0;
};

// Tracks per-open playback statistics that outlive individual renderers
// (startup, rebuffering, seeks, retired video counts) and drives periodic
// stats logging. Not thread-safe: callers synchronize access externally
// (Player holds |mutex_| across every call).
class PlayerStatsTracker {
 public:
  // Playback logs its stats this often while active.
  static constexpr int64_t kLogInterval = 5 * kMicrosPerSecond;

  // Resets all per-open counters and anchors startup/session timing at
  // |now_monotonic| (MonotonicMicros()).
  void ResetForOpen(int64_t now_monotonic);

  // Records the first transition to ready since ResetForOpen() and logs
  // startup latency. Later calls for the same open are ignored.
  void OnReady(int64_t now_monotonic);

  // Starts or finishes a rebuffer episode (MonotonicMicros() timebase).
  // EndRebuffer() is a no-op when not currently rebuffering.
  void StartRebuffer(int64_t now_monotonic);
  void EndRebuffer(int64_t now_monotonic);

  // Tracks user-initiated seek latency (MonotonicMicros() timebase) and logs
  // completion for |target_us|.
  void OnSeekRequested(int64_t now_monotonic);
  void OnSeekCompleted(int64_t now_monotonic, int64_t target_us);

  // Carries forward frame counts from a video renderer that is being replaced.
  void RetireVideo(int64_t rendered, int64_t dropped, int64_t decoded);

  // Adds retired video counts onto |stats| and populates startup, rebuffer
  // (including any in-progress episode up to |now_monotonic|), and seek
  // fields.
  void Fill(int64_t now_monotonic, PlayerStats* stats) const;

  // Logs the session-close summary for |stats| at |now_monotonic|.
  void LogCloseSummary(int64_t now_monotonic, const PlayerStats& stats) const;

  // Logs delta stats every kLogInterval while |live| or |clock_running|
  // (|now| in the NowMicros() timebase): live input at kInfo ("live"), other
  // input at kDebug ("player"). Invokes |sample_stats| only when a baseline
  // or interval sample is actually due.
  template <typename SampleFn>
  void MaybeLog(int64_t now,
                bool live,
                bool clock_running,
                SampleFn&& sample_stats) {
    if (ShouldSampleLog(now, live || clock_running)) {
      RecordLogSample(now, live, sample_stats());
    }
  }

 private:
  bool ShouldSampleLog(int64_t now, bool active);
  void RecordLogSample(int64_t now, bool live, const PlayerStats& stats);

  // When the next periodic line is due, and the counts the last one ended at.
  int64_t log_at_ = kNoTimestamp;
  PlayerStats logged_;

  // Counts since the open that outlive renderers.
  int64_t retired_rendered_ = 0;
  int64_t retired_dropped_ = 0;
  int64_t retired_decoded_ = 0;

  // MonotonicMicros() times: of the open, of the last user seek request, and
  // since when playback is rebuffering (kNoTimestamp when it is not).
  int64_t open_time_ = kNoTimestamp;
  int64_t startup_time_ = 0;
  int64_t rebuffer_start_ = kNoTimestamp;
  int64_t rebuffer_count_ = 0;
  int64_t rebuffer_time_ = 0;
  int64_t seek_request_time_ = kNoTimestamp;
  int64_t seek_count_ = 0;
  int64_t last_seek_time_ = 0;
};

}  // namespace lychee

#endif  // LYCHEE_PIPELINE_PLAYER_PLAYER_STATS_H_
