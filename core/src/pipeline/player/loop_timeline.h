#ifndef LYCHEE_PIPELINE_PLAYER_LOOP_TIMELINE_H_
#define LYCHEE_PIPELINE_PLAYER_LOOP_TIMELINE_H_

#include <cstdint>
#include <map>
#include <mutex>

#include "base/time.h"

namespace lychee {

// Tracks how looped passes and gaplessly joined next items map onto an item's
// file timeline, along with per-stream packet spans observed by the read
// thread.
//
// Concurrency and lock ordering:
// - Mutating methods (*Locked) and locked query methods (*Locked) are called
//   under Player::mutex_.
// - Read-thread helpers (RecordPacketSpan(), ComputeLoopSpan(), loops(),
//   item_base(), NextPassBoundary(), CurrentPassOffset()) follow the existing
//   Player invariant: the read thread is the sole writer of |spans_| while
//   running, and writes |loops_| / |item_base_| / |loop_start_| /
//   |loop_length_| under Player::mutex_ (or the control thread writes them
//   under Player::mutex_ while the read thread is parked), so the read thread
//   may read those scalars without Player::mutex_.
// - UnloopedPts() runs on the caller's frame-pull thread and acquires only
//   |map_mutex_|, never Player::mutex_.
// - Lock order is strictly Player::mutex_ -> map_mutex_, never reversed.
class LoopTimeline {
 public:
  // A loop trims at most this much from the container's start and end where
  // the tracks' own packet span is shorter (codec priming / encoder padding).
  static constexpr int64_t kMaxLoopTrim = 100 * kMicrosPerMilli;

  struct LoopSpan {
    int64_t start = 0;
    int64_t length = 0;
  };

  // Maps a frame's media timestamp back to its file timestamp. Safe to call
  // from any thread without holding Player::mutex_; takes only |map_mutex_|.
  int64_t UnloopedPts(int64_t pts) const;

  // Read thread only (unlocked): records a packet's file-time span for
  // |stream_index| (video or audio).
  void RecordPacketSpan(int stream_index, int64_t pts, int64_t duration);

  // Read thread only (unlocked): computes the trimmed loop span from recorded
  // stream spans for |video_stream| and |audio_stream| against the container
  // range [file_start, file_start + file_duration].
  LoopSpan ComputeLoopSpan(int64_t file_start,
                           int64_t file_duration,
                           int video_stream,
                           int audio_stream) const;

  // Read-thread (unlocked while running) or Player::mutex_-held queries.
  bool IsFirstPass() const { return loops_ == 0; }

  // Media time of the boundary ending the pass currently being read:
  // item_base_ + loop_start_ + (loops_ + 1) * loop_length_.
  int64_t NextPassBoundary() const {
    return item_base_ + loop_start_ + (loops_ + 1) * loop_length_;
  }

  // Offset applied to packets of the item/pass currently being read.
  int64_t CurrentPassOffset() const {
    return item_base_ + (loops_ ? loops_ * loop_length_ : 0);
  }

  // Elapsed time on the current item's timeline (excluding pass wraps),
  // relative to |file_start|.
  int64_t ItemElapsed(int64_t media_time, int64_t file_start) const {
    return media_time - file_start - item_base_;
  }

  // Offset applied to a seek target on the media timeline. A resync stays in
  // the current item/pass; other seeks return to the file's timeline.
  int64_t SeekMediaOffset(bool resync, int64_t loops) const {
    return (resync ? item_base_ : 0) + (loops ? loops * loop_length_ : 0);
  }

  // Player::mutex_-held queries.
  // Maps |media_time| onto the file's timeline, relative to |file_start|.
  int64_t FileTimeLocked(int64_t media_time, int64_t file_start = 0) const;
  // Maps |media_time| relative to the item active at |reference_time| and
  // |file_start|, keeping position, duration and tracks switching together
  // until CrossJoinLocked().
  int64_t ItemPositionLocked(int64_t media_time,
                             int64_t reference_time,
                             int64_t file_start) const;
  // Returns the loop pass index at |now| for a track-change resync, and sets
  // |*same_pass_as_redraw| when |redraw_pts| is in the same pass as |now|.
  int64_t ResyncLoopsLocked(int64_t now,
                            int64_t redraw_pts,
                            bool* same_pass_as_redraw) const;

  // Player::mutex_-held state transitions; each republishes |published_map_|.

  // Full reset (StopPipeline / AdvanceToNext while read thread is parked).
  void ResetLocked();
  // Commits a computed loop span (first wrap or gapless join).
  void SetLoopSpanLocked(const LoopSpan& span);
  // Advances |loops_| by one after wrapping the demuxer to the start; returns
  // the new pass index.
  int64_t AdvanceLoopPassLocked();
  // Updates |loop_end_| when looping changes or after a wrap while !looping.
  // Returns the end time to apply to renderers (or kNoTimestamp).
  int64_t ApplyLoopEndLocked(bool looping, int64_t now);
  // Records a gaplessly joined next item starting at |join_at| with offset
  // |join_base|, clearing |spans_| so subsequent packets record the joined
  // item's spans.
  void BeginJoinLocked(int64_t join_at, int64_t join_base);
  // Promotes the joined item to the current item once the clock crosses
  // |join_at|. Preserves |spans_| already collected for the joined item.
  void CrossJoinLocked();
  // Cancels a joined next item before it starts (read thread parked) and
  // clears |spans_|.
  void CancelJoinLocked();
  // Applies seek state (read thread parked).
  void ApplySeekLocked(bool resync, int64_t loops);

 private:
  // Snapshot of the timeline mapping published to |map_mutex_| for
  // lock-free-of-Player::mutex_ frame pulls in UnloopedPts().
  struct LoopMap {
    int64_t base = 0;
    int64_t loops = 0;
    int64_t start = 0;
    int64_t length = 0;
    int64_t end = kNoTimestamp;
    // From |join_at| on, media time is the joined item's file time plus
    // |join_base|.
    int64_t join_at = kNoTimestamp;
    int64_t join_base = 0;

    // Media time less the file time playing at |media_time|.
    int64_t Offset(int64_t media_time) const;
  };

  // Read thread only: the file time each video and audio stream's packets
  // span, over all reads since the open (or since BeginJoinLocked()).
  struct StreamSpan {
    int64_t first = kNoTimestamp;
    int64_t end = kNoTimestamp;
    // A packet with a timestamp but no duration: the end is unknown.
    bool open_end = false;
  };

  LoopMap CurrentMapLocked() const;
  int64_t OffsetLocked(int64_t media_time) const;
  void PublishMapLocked();

  int64_t loops_ = 0;
  int64_t item_base_ = 0;
  int64_t loop_start_ = 0;
  int64_t loop_length_ = 0;
  int64_t loop_end_ = kNoTimestamp;
  int64_t join_at_ = kNoTimestamp;
  int64_t join_base_ = 0;
  std::map<int, StreamSpan> spans_;

  mutable std::mutex map_mutex_;
  LoopMap published_map_;
};

}  // namespace lychee

#endif  // LYCHEE_PIPELINE_PLAYER_LOOP_TIMELINE_H_
