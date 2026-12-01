#include "pipeline/player/loop_timeline.h"

#include <atomic>
#include <mutex>
#include <thread>

#include "test.h"

namespace lychee {
namespace {

constexpr int64_t kMs = kMicrosPerMilli;
constexpr int64_t kSec = kMicrosPerSecond;

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(LoopTimeline, UnloopedPtsMultiPassAndLoopEnd) {
  LoopTimeline timeline;

  EXPECT_EQ(timeline.UnloopedPts(kNoTimestamp), kNoTimestamp);
  EXPECT_EQ(timeline.UnloopedPts(250 * kMs), 250 * kMs);
  EXPECT_EQ(timeline.FileTimeLocked(250 * kMs), 250 * kMs);
  EXPECT_TRUE(timeline.IsFirstPass());
  EXPECT_EQ(timeline.CurrentPassOffset(), 0);

  // Container [0, 2000ms], trimmed loop span [20ms, 1980ms] (length 1960ms).
  timeline.SetLoopSpanLocked({20 * kMs, 1960 * kMs});
  EXPECT_EQ(timeline.NextPassBoundary(), 1980 * kMs);

  // Wrap into pass 1 and pass 2.
  EXPECT_EQ(timeline.AdvanceLoopPassLocked(), 1);
  EXPECT_TRUE(!timeline.IsFirstPass());
  EXPECT_EQ(timeline.CurrentPassOffset(), 1960 * kMs);
  EXPECT_EQ(timeline.NextPassBoundary(), 20 * kMs + 2 * (1960 * kMs));

  EXPECT_EQ(timeline.AdvanceLoopPassLocked(), 2);
  EXPECT_EQ(timeline.CurrentPassOffset(), 2 * (1960 * kMs));

  // Pass 0 includes priming before loop_start (clamped to pass 0).
  EXPECT_EQ(timeline.UnloopedPts(10 * kMs), 10 * kMs);
  EXPECT_EQ(timeline.UnloopedPts(1500 * kMs), 1500 * kMs);
  // Pass 1 starts at 1980ms -> file time 20ms.
  EXPECT_EQ(timeline.UnloopedPts(1980 * kMs), 20 * kMs);
  EXPECT_EQ(timeline.UnloopedPts(2500 * kMs), 2500 * kMs - 1960 * kMs);
  // Pass 2 starts at 3940ms -> file time 20ms.
  EXPECT_EQ(timeline.UnloopedPts(3940 * kMs), 20 * kMs);
  // Beyond pass 2 clamps to loops_ (2).
  EXPECT_EQ(timeline.UnloopedPts(9000 * kMs), 9000 * kMs - 2 * (1960 * kMs));
  bool same_pass = false;
  EXPECT_EQ(timeline.ResyncLoopsLocked(2500 * kMs, 2100 * kMs, &same_pass), 1);
  EXPECT_TRUE(same_pass);
  EXPECT_EQ(timeline.ResyncLoopsLocked(4000 * kMs, 2100 * kMs, &same_pass), 2);
  EXPECT_TRUE(!same_pass);

  // Turning looping off while playing pass 1 ends playback at the end of pass 1
  // (3940ms), and timestamps at/past the end stay mapped to pass 1.
  const int64_t end =
      timeline.ApplyLoopEndLocked(/*looping=*/false, 2500 * kMs);
  EXPECT_EQ(end, 20 * kMs + 2 * (1960 * kMs));
  EXPECT_EQ(timeline.UnloopedPts(end), end - 1960 * kMs);
  EXPECT_EQ(timeline.UnloopedPts(end + 500 * kMs),
            end + 500 * kMs - 1960 * kMs);

  // Turning looping back on clears loop_end_.
  EXPECT_EQ(timeline.ApplyLoopEndLocked(/*looping=*/true, 2500 * kMs),
            kNoTimestamp);
  EXPECT_EQ(timeline.UnloopedPts(end), 20 * kMs);

  // Turning looping off while already in the latest read pass (pass 2) sets no
  // early end.
  EXPECT_EQ(timeline.ApplyLoopEndLocked(/*looping=*/false, 4200 * kMs),
            kNoTimestamp);
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(LoopTimeline, ComputeLoopSpanTrimmingAndFallbacks) {
  // Audio starts at 0 with priming, video starts at 40ms; video ends at 960ms,
  // audio ends at 980ms, container is [0, 1000ms]. Both trims <= 100ms.
  {
    LoopTimeline timeline;
    timeline.RecordPacketSpan(0, kNoTimestamp, 33 * kMs);
    timeline.RecordPacketSpan(0, 40 * kMs, 40 * kMs);
    timeline.RecordPacketSpan(0, 920 * kMs, 40 * kMs);
    timeline.RecordPacketSpan(1, 0, 20 * kMs);
    timeline.RecordPacketSpan(1, 960 * kMs, 20 * kMs);

    const LoopTimeline::LoopSpan span =
        timeline.ComputeLoopSpan(0, 1 * kSec, /*video_stream=*/0,
                                 /*audio_stream=*/1);
    EXPECT_EQ(span.start, 40 * kMs);
    EXPECT_EQ(span.length, 920 * kMs);
  }

  // Trim exceeding kMaxLoopTrim (100ms) is ignored for both start and end.
  {
    LoopTimeline timeline;
    timeline.RecordPacketSpan(0, 150 * kMs, 50 * kMs);
    timeline.RecordPacketSpan(0, 800 * kMs, 50 * kMs);
    const LoopTimeline::LoopSpan span =
        timeline.ComputeLoopSpan(0, 1 * kSec, /*video_stream=*/0,
                                 /*audio_stream=*/-1);
    EXPECT_EQ(span.start, 0);
    EXPECT_EQ(span.length, 1 * kSec);
  }

  // Packet with duration <= 0 leaves end open until a later packet with
  // positive duration extends or matches the end.
  {
    LoopTimeline timeline;
    timeline.RecordPacketSpan(0, 20 * kMs, 40 * kMs);
    timeline.RecordPacketSpan(0, 950 * kMs, 0);
    const LoopTimeline::LoopSpan open_span =
        timeline.ComputeLoopSpan(0, 1 * kSec, 0, -1);
    EXPECT_EQ(open_span.start, 20 * kMs);
    EXPECT_EQ(open_span.length, 980 * kMs);

    timeline.RecordPacketSpan(0, 950 * kMs, 20 * kMs);
    const LoopTimeline::LoopSpan closed_span =
        timeline.ComputeLoopSpan(0, 1 * kSec, 0, -1);
    EXPECT_EQ(closed_span.start, 20 * kMs);
    EXPECT_EQ(closed_span.length, 950 * kMs);
  }

  // Missing packets for a selected stream falls back to container range.
  {
    LoopTimeline timeline;
    timeline.RecordPacketSpan(0, 30 * kMs, 940 * kMs);
    const LoopTimeline::LoopSpan span =
        timeline.ComputeLoopSpan(100 * kMs, 1 * kSec, /*video_stream=*/0,
                                 /*audio_stream=*/1);
    EXPECT_EQ(span.start, 100 * kMs);
    EXPECT_EQ(span.length, 1 * kSec);
  }
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(LoopTimeline, GaplessJoinCrossCancelAndSeek) {
  LoopTimeline timeline;
  // Item 1: file range [0, 1000ms], trimmed span [0, 980ms].
  timeline.RecordPacketSpan(0, 0, 980 * kMs);
  const LoopTimeline::LoopSpan item1_span =
      timeline.ComputeLoopSpan(0, 1 * kSec, 0, -1);
  timeline.SetLoopSpanLocked(item1_span);
  const int64_t join_at = timeline.NextPassBoundary();
  EXPECT_EQ(join_at, 980 * kMs);

  // Item 2 starts at file start_time = 200ms, so join_base = 980ms - 200ms.
  const int64_t item2_start = 200 * kMs;
  const int64_t join_base = join_at - item2_start;
  timeline.BeginJoinLocked(join_at, join_base);

  // Before CrossJoinLocked: FileTimeLocked/UnloopedPts switch at join_at,
  // while ItemPositionLocked keeps item 1's base so position/duration switch
  // together.
  EXPECT_EQ(timeline.UnloopedPts(900 * kMs), 900 * kMs);
  EXPECT_EQ(timeline.UnloopedPts(join_at), item2_start);
  EXPECT_EQ(timeline.UnloopedPts(join_at + 300 * kMs), item2_start + 300 * kMs);
  EXPECT_EQ(timeline.FileTimeLocked(join_at), item2_start);
  EXPECT_EQ(timeline.ItemPositionLocked(join_at, join_at, 0), join_at);
  EXPECT_EQ(timeline.ItemElapsed(join_at, 0), join_at);

  // Packets of item 2 read before CrossJoinLocked record into spans_.
  timeline.RecordPacketSpan(0, item2_start + 10 * kMs, 480 * kMs);

  // Crossing promotes join_base to item_base_ and preserves item 2's spans_.
  timeline.CrossJoinLocked();
  EXPECT_TRUE(timeline.IsFirstPass());
  EXPECT_EQ(timeline.ItemElapsed(join_at, item2_start), 0);
  EXPECT_EQ(timeline.ItemPositionLocked(join_at, join_at, item2_start), 0);
  EXPECT_EQ(timeline.UnloopedPts(join_at + 100 * kMs), item2_start + 100 * kMs);

  // Item 2 can now compute its own trimmed loop span from the spans recorded
  // while joined, and loop on top of item_base_.
  const LoopTimeline::LoopSpan item2_span =
      timeline.ComputeLoopSpan(item2_start, 500 * kMs, 0, -1);
  EXPECT_EQ(item2_span.start, item2_start + 10 * kMs);
  EXPECT_EQ(item2_span.length, 480 * kMs);
  timeline.SetLoopSpanLocked(item2_span);
  EXPECT_EQ(timeline.NextPassBoundary(),
            join_base + item2_span.start + item2_span.length);
  EXPECT_EQ(timeline.AdvanceLoopPassLocked(), 1);
  EXPECT_EQ(timeline.CurrentPassOffset(), join_base + 480 * kMs);
  EXPECT_EQ(timeline.UnloopedPts(join_base + item2_span.start + 480 * kMs),
            item2_span.start);

  // Resync seek keeps item_base_ and pass count; user seek clears item_base_.
  EXPECT_EQ(timeline.SeekMediaOffset(/*resync=*/true, /*loops=*/1),
            join_base + 480 * kMs);
  EXPECT_EQ(timeline.SeekMediaOffset(/*resync=*/false, /*loops=*/0), 0);
  timeline.ApplySeekLocked(/*resync=*/true, /*loops=*/1);
  EXPECT_TRUE(!timeline.IsFirstPass());
  EXPECT_EQ(timeline.ItemElapsed(join_at, item2_start), 0);

  timeline.ApplySeekLocked(/*resync=*/false, /*loops=*/0);
  EXPECT_TRUE(timeline.IsFirstPass());
  EXPECT_EQ(timeline.ItemElapsed(300 * kMs, 0), 300 * kMs);
  EXPECT_EQ(timeline.UnloopedPts(300 * kMs), 300 * kMs);

  // CancelJoinLocked clears the pending join and recorded spans.
  timeline.BeginJoinLocked(1 * kSec, 1 * kSec);
  timeline.RecordPacketSpan(0, 10 * kMs, 500 * kMs);
  timeline.CancelJoinLocked();
  EXPECT_EQ(timeline.UnloopedPts(1200 * kMs), 1200 * kMs);
  const LoopTimeline::LoopSpan fallback =
      timeline.ComputeLoopSpan(0, 1 * kSec, 0, -1);
  EXPECT_EQ(fallback.start, 0);
  EXPECT_EQ(fallback.length, 1 * kSec);

  // ResetLocked clears everything back to initial state.
  timeline.SetLoopSpanLocked({20 * kMs, 900 * kMs});
  timeline.AdvanceLoopPassLocked();
  timeline.ResetLocked();
  EXPECT_TRUE(timeline.IsFirstPass());
  EXPECT_EQ(timeline.CurrentPassOffset(), 0);
  EXPECT_EQ(timeline.NextPassBoundary(), 0);
  EXPECT_EQ(timeline.UnloopedPts(1500 * kMs), 1500 * kMs);
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(LoopTimeline, ConcurrentUnloopedPtsIsRaceFree) {
  LoopTimeline timeline;
  std::mutex player_mutex;
  std::atomic<bool> stop{false};

  std::thread reader([&] {
    int64_t pts = 0;
    while (!stop.load(std::memory_order_relaxed)) {
      const int64_t unlooped = timeline.UnloopedPts(pts);
      EXPECT_TRUE(unlooped != kNoTimestamp);
      pts = (pts + 33 * kMs) % (5 * kSec);
    }
  });

  for (int i = 0; i < 200; ++i) {
    std::lock_guard<std::mutex> lock(player_mutex);
    timeline.SetLoopSpanLocked({0, 1 * kSec});
    timeline.AdvanceLoopPassLocked();
    timeline.ApplyLoopEndLocked(/*looping=*/false, 500 * kMs);
    timeline.ApplyLoopEndLocked(/*looping=*/true, 500 * kMs);
    timeline.BeginJoinLocked(2 * kSec, 2 * kSec);
    timeline.CrossJoinLocked();
    timeline.ApplySeekLocked(/*resync=*/false, /*loops=*/0);
    timeline.ResetLocked();
  }

  stop.store(true, std::memory_order_relaxed);
  reader.join();
}

}  // namespace
}  // namespace lychee
