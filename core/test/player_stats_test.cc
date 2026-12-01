#include "pipeline/player/player_stats.h"

#include <string>
#include <utility>
#include <vector>

#include "base/log.h"
#include "test.h"

namespace lychee {
namespace {

struct CapturedLog {
  int level = 0;
  std::string message;
};

class ScopedLogCapture {
 public:
  explicit ScopedLogCapture(LogLevel level) : previous_level_(GetLogLevel()) {
    SetLogLevel(level);
    SetLogSink(&ScopedLogCapture::Sink, this);
  }
  ~ScopedLogCapture() {
    SetLogSink(nullptr, nullptr);
    SetLogLevel(previous_level_);
  }

  const std::vector<CapturedLog>& logs() const { return logs_; }
  void Clear() { logs_.clear(); }

 private:
  static void Sink(void* user_data, int level, const char* message) {
    auto* self = static_cast<ScopedLogCapture*>(user_data);
    self->logs_.push_back({level, message});
  }

  LogLevel previous_level_;
  std::vector<CapturedLog> logs_;
};

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(PlayerStatsTracker, StartupAndReset) {
  ScopedLogCapture capture(LogLevel::kInfo);
  PlayerStatsTracker tracker;

  // Ready before ResetForOpen is ignored.
  tracker.OnReady(500 * kMicrosPerMilli);
  PlayerStats stats;
  tracker.Fill(500 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.startup_time, 0);
  EXPECT_EQ(capture.logs().size(), size_t{0});

  // First ready records elapsed startup latency and logs once.
  tracker.ResetForOpen(1000 * kMicrosPerMilli);
  tracker.OnReady(1250 * kMicrosPerMilli);
  tracker.OnReady(2000 * kMicrosPerMilli);
  stats = PlayerStats();
  tracker.Fill(2000 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.startup_time, 250 * kMicrosPerMilli);
  EXPECT_EQ(capture.logs().size(), size_t{1});
  EXPECT_EQ(capture.logs()[0].message,
            "[I/player] ready 250 ms after the open");

  // Same-timestamp ready clamps to at least 1 us so later OnReady stays a
  // no-op.
  capture.Clear();
  tracker.ResetForOpen(3000 * kMicrosPerMilli);
  tracker.OnReady(3000 * kMicrosPerMilli);
  tracker.OnReady(3500 * kMicrosPerMilli);
  stats = PlayerStats();
  tracker.Fill(3500 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.startup_time, 1);
  EXPECT_EQ(capture.logs().size(), size_t{1});
  EXPECT_EQ(capture.logs()[0].message, "[I/player] ready 0 ms after the open");
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(PlayerStatsTracker, RebufferLifecycle) {
  ScopedLogCapture capture(LogLevel::kInfo);
  PlayerStatsTracker tracker;
  tracker.ResetForOpen(0);

  // Ending when not rebuffering is a no-op.
  tracker.EndRebuffer(100 * kMicrosPerMilli);
  EXPECT_EQ(capture.logs().size(), size_t{0});

  // In-progress rebuffer is reflected in Fill().
  tracker.StartRebuffer(1000 * kMicrosPerMilli);
  PlayerStats stats;
  tracker.Fill(1300 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.rebuffer_count, 1);
  EXPECT_EQ(stats.rebuffer_time, 300 * kMicrosPerMilli);

  // Ending commits the duration and logs once.
  tracker.EndRebuffer(1450 * kMicrosPerMilli);
  tracker.EndRebuffer(1600 * kMicrosPerMilli);
  EXPECT_EQ(capture.logs().size(), size_t{1});
  EXPECT_EQ(capture.logs()[0].message, "[I/player] rebuffered for 450 ms");

  // A second rebuffer accumulates into count and total time.
  tracker.StartRebuffer(2000 * kMicrosPerMilli);
  tracker.EndRebuffer(2200 * kMicrosPerMilli);
  stats = PlayerStats();
  tracker.Fill(3000 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.rebuffer_count, 2);
  EXPECT_EQ(stats.rebuffer_time, 650 * kMicrosPerMilli);
  EXPECT_EQ(capture.logs().size(), size_t{2});
  EXPECT_EQ(capture.logs()[1].message, "[I/player] rebuffered for 200 ms");
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(PlayerStatsTracker, SeekAndRetiredVideoAndCloseSummary) {
  ScopedLogCapture capture(LogLevel::kInfo);
  PlayerStatsTracker tracker;
  tracker.ResetForOpen(1000 * kMicrosPerMilli);
  tracker.OnReady(1100 * kMicrosPerMilli);

  // Seek completed without a prior request increments count, keeps latency 0.
  tracker.OnSeekCompleted(1500 * kMicrosPerMilli, 2000000);
  PlayerStats stats;
  tracker.Fill(1500 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.seek_count, 1);
  EXPECT_EQ(stats.last_seek_time, 0);

  // Requested seek measures elapsed latency and logs target and duration.
  tracker.OnSeekRequested(2000 * kMicrosPerMilli);
  tracker.OnSeekCompleted(2085 * kMicrosPerMilli, 5000000);
  EXPECT_EQ(capture.logs().back().message,
            "[I/player] seek to 5000000 us done in 85 ms");

  // Retired video counts add onto active renderer counts in Fill().
  tracker.RetireVideo(10, 2, 12);
  tracker.RetireVideo(20, 1, 22);
  stats = PlayerStats();
  stats.frames_rendered = 5;
  stats.frames_dropped = 1;
  stats.frames_decoded = 6;
  stats.video_bytes_read = 123000;
  stats.audio_bytes_read = 45000;
  tracker.Fill(2500 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.frames_rendered, 35);
  EXPECT_EQ(stats.frames_dropped, 4);
  EXPECT_EQ(stats.frames_decoded, 40);
  EXPECT_EQ(stats.seek_count, 2);
  EXPECT_EQ(stats.last_seek_time, 85 * kMicrosPerMilli);

  capture.Clear();
  tracker.LogCloseSummary(3500 * kMicrosPerMilli, stats);
  EXPECT_EQ(capture.logs().size(), size_t{1});
  EXPECT_EQ(capture.logs()[0].message,
            "[I/player] closed after 2500 ms: video 40 decoded, 35 rendered, "
            "4 dropped; read video 123 kB, audio 45 kB; startup 100 ms; "
            "0 rebuffers, 0 ms; 2 seeks");

  // ResetForOpen clears retired counts and counters.
  tracker.ResetForOpen(4000 * kMicrosPerMilli);
  stats = PlayerStats();
  tracker.Fill(4100 * kMicrosPerMilli, &stats);
  EXPECT_EQ(stats.frames_rendered, 0);
  EXPECT_EQ(stats.frames_dropped, 0);
  EXPECT_EQ(stats.frames_decoded, 0);
  EXPECT_EQ(stats.startup_time, 0);
  EXPECT_EQ(stats.seek_count, 0);
  EXPECT_EQ(stats.last_seek_time, 0);
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(PlayerStatsTracker, PeriodicLogCadenceAndPauseReset) {
  ScopedLogCapture capture(LogLevel::kDebug);
  PlayerStatsTracker tracker;
  tracker.ResetForOpen(0);

  int sample_calls = 0;
  PlayerStats current;
  current.video_decoder = "vt";
  current.hardware = true;
  current.audio_decoder = "aac";
  current.video_decode_time = 2500;
  current.video_offset = 1500;
  current.audio_output_latency = 12 * kMicrosPerMilli;
  current.video_buffered = 800 * kMicrosPerMilli;
  current.audio_buffered = 900 * kMicrosPerMilli;
  current.download_rate = 4500000;
  current.variant_bandwidth = 3000000;

  auto sample = [&] {
    sample_calls++;
    return current;
  };

  // Inactive non-live playback does not sample or log.
  tracker.MaybeLog(0, /*live=*/false, /*clock_running=*/false, sample);
  EXPECT_EQ(sample_calls, 0);
  EXPECT_EQ(capture.logs().size(), size_t{0});

  // First active tick records the baseline without emitting a log line.
  const int64_t t0 = 10 * kMicrosPerSecond;
  tracker.MaybeLog(t0, /*live=*/false, /*clock_running=*/true, sample);
  EXPECT_EQ(sample_calls, 1);
  EXPECT_EQ(capture.logs().size(), size_t{0});

  // Before kLogInterval elapses, the sampler is not invoked.
  tracker.MaybeLog(t0 + PlayerStatsTracker::kLogInterval - 1, /*live=*/false,
                   /*clock_running=*/true, sample);
  EXPECT_EQ(sample_calls, 1);
  EXPECT_EQ(capture.logs().size(), size_t{0});

  // At t0 + kLogInterval, emits a debug delta line tagged "player".
  current.frames_rendered = 150;
  current.frames_dropped = 2;
  current.video_bytes_read = 500000;
  current.audio_bytes_read = 62500;
  tracker.MaybeLog(t0 + PlayerStatsTracker::kLogInterval, /*live=*/false,
                   /*clock_running=*/true, sample);
  EXPECT_EQ(sample_calls, 2);
  EXPECT_EQ(capture.logs().size(), size_t{1});
  EXPECT_EQ(capture.logs()[0].level, static_cast<int>(LogLevel::kDebug));
  EXPECT_EQ(capture.logs()[0].message,
            "[D/player] video vt hw 30.0 fps, 2 dropped, decode 2.5 ms, "
            "offset 1.5 ms, read 800 kbit/s; audio aac read 100 kbit/s, "
            "latency 12 ms; buffered video 800 ms, audio 900 ms; "
            "download 4500 kbit/s, variant 3000 kbit/s");

  // Pausing resets the cadence: resuming captures a new baseline with no log.
  capture.Clear();
  const int64_t t_pause =
      t0 + PlayerStatsTracker::kLogInterval + kMicrosPerSecond;
  tracker.MaybeLog(t_pause, /*live=*/false, /*clock_running=*/false, sample);
  EXPECT_EQ(sample_calls, 2);
  const int64_t t_resume = t_pause + 20 * kMicrosPerSecond;
  tracker.MaybeLog(t_resume, /*live=*/false, /*clock_running=*/true, sample);
  EXPECT_EQ(sample_calls, 3);
  EXPECT_EQ(capture.logs().size(), size_t{0});

  // At kInfo, non-live debug lines are suppressed even when due.
  SetLogLevel(LogLevel::kInfo);
  current.frames_rendered = 300;
  tracker.MaybeLog(t_resume + PlayerStatsTracker::kLogInterval, /*live=*/false,
                   /*clock_running=*/true, sample);
  EXPECT_EQ(sample_calls, 4);
  EXPECT_EQ(capture.logs().size(), size_t{0});
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(PlayerStatsTracker, PeriodicLogLiveAtInfo) {
  ScopedLogCapture capture(LogLevel::kInfo);
  PlayerStatsTracker tracker;
  tracker.ResetForOpen(0);

  PlayerStats current;
  current.video_decoder = "vt";
  current.hardware = true;
  current.audio_decoder = "aac";
  current.live_audio_behind = 25 * kMicrosPerMilli;
  current.video_buffered = 40 * kMicrosPerMilli;
  current.audio_buffered = 50 * kMicrosPerMilli;

  const int64_t t0 = 5 * kMicrosPerSecond;
  tracker.MaybeLog(t0, /*live=*/true, /*clock_running=*/false,
                   [&] { return current; });
  EXPECT_EQ(capture.logs().size(), size_t{0});

  current.frames_rendered = 300;
  current.frames_dropped = 1;
  current.live_video_packets_dropped = 3;
  current.video_bytes_read = 1250000;
  current.live_audio_late = 15 * kMicrosPerMilli;
  current.live_audio_silence = 8 * kMicrosPerMilli;
  tracker.MaybeLog(t0 + PlayerStatsTracker::kLogInterval, /*live=*/true,
                   /*clock_running=*/false, [&] { return current; });
  EXPECT_EQ(capture.logs().size(), size_t{1});
  EXPECT_EQ(capture.logs()[0].level, static_cast<int>(LogLevel::kInfo));
  EXPECT_EQ(capture.logs()[0].message,
            "[I/live] video vt hw 60.0 fps, 1 dropped, 3 packets dropped, "
            "read 2000 kbit/s; audio aac late 15 ms, silence 8 ms, "
            "behind 25 ms; buffered video 40 ms, audio 50 ms");
}

}  // namespace
}  // namespace lychee
