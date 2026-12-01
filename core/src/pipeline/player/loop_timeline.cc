#include "pipeline/player/loop_timeline.h"

#include <algorithm>

namespace lychee {

int64_t LoopTimeline::LoopMap::Offset(int64_t media_time) const {
  // A joined item's single pass.
  if (join_at != kNoTimestamp && media_time >= join_at) {
    return join_base;
  }
  if (loops == 0) {
    return base;
  }
  // Still the last pass when it ends there.
  if (end != kNoTimestamp) {
    media_time = std::min(media_time, end - 1);
  }
  // Pass 0 runs from the file's start to |start| + |length|.
  const int64_t pass =
      std::clamp<int64_t>((media_time - base - start) / length, 0, loops);
  return base + pass * length;
}

int64_t LoopTimeline::UnloopedPts(int64_t pts) const {
  if (pts == kNoTimestamp) {
    return pts;
  }
  std::lock_guard<std::mutex> lock(map_mutex_);
  return pts - published_map_.Offset(pts);
}

void LoopTimeline::RecordPacketSpan(int stream_index,
                                    int64_t pts,
                                    int64_t duration) {
  if (pts == kNoTimestamp) {
    return;
  }
  StreamSpan& span = spans_[stream_index];
  if (span.first == kNoTimestamp || pts < span.first) {
    span.first = pts;
  }
  const int64_t end = pts + std::max<int64_t>(duration, 0);
  if (span.end == kNoTimestamp || end >= span.end) {
    span.end = end;
    span.open_end = duration <= 0;
  }
}

LoopTimeline::LoopSpan LoopTimeline::ComputeLoopSpan(int64_t file_start,
                                                     int64_t file_duration,
                                                     int video_stream,
                                                     int audio_stream) const {
  // The container's duration may count codec padding past the tracks'
  // end (Matroska and WebM written by FFmpeg: Duration on the block
  // timeline, rounded up), and audio may start with priming before the
  // video (MPEG-TS, which has no edit list). Each would play as silence
  // at every seam, so later passes take the span all selected tracks
  // cover, when it differs by padding alone. The first pass keeps the
  // file's own start.
  const int64_t file_end = file_start + file_duration;
  int64_t start = file_start;
  int64_t end = kInfiniteTime;
  bool start_known = true;
  bool end_known = true;
  for (int stream : {video_stream, audio_stream}) {
    if (stream < 0) {
      continue;
    }
    auto it = spans_.find(stream);
    if (it == spans_.end()) {
      start_known = end_known = false;
      break;
    }
    start = std::max(start, it->second.first);
    if (it->second.open_end) {
      end_known = false;
    } else {
      end = std::min(end, it->second.end);
    }
  }
  int64_t loop_start = file_start;
  int64_t loop_end = file_end;
  if (start_known && start - file_start <= kMaxLoopTrim) {
    loop_start = start;
  }
  if (end_known && end < file_end && file_end - end <= kMaxLoopTrim) {
    loop_end = end;
  }
  if (loop_end - loop_start <= 0) {
    loop_start = file_start;
    loop_end = file_end;
  }
  return LoopSpan{loop_start, loop_end - loop_start};
}

LoopTimeline::LoopMap LoopTimeline::CurrentMapLocked() const {
  return LoopMap{item_base_, loops_,   loop_start_, loop_length_,
                 loop_end_,  join_at_, join_base_};
}

int64_t LoopTimeline::OffsetLocked(int64_t media_time) const {
  return CurrentMapLocked().Offset(media_time);
}

int64_t LoopTimeline::FileTimeLocked(int64_t media_time,
                                     int64_t file_start) const {
  return media_time - OffsetLocked(media_time) - file_start;
}

int64_t LoopTimeline::ItemPositionLocked(int64_t media_time,
                                         int64_t reference_time,
                                         int64_t file_start) const {
  // The item before a joined one has a single pass (JoinNext()).
  const int64_t offset =
      join_at_ != kNoTimestamp ? item_base_ : OffsetLocked(reference_time);
  return media_time - offset - file_start;
}

int64_t LoopTimeline::ResyncLoopsLocked(int64_t now,
                                        int64_t redraw_pts,
                                        bool* same_pass_as_redraw) const {
  const int64_t offset = OffsetLocked(now);
  if (same_pass_as_redraw) {
    *same_pass_as_redraw =
        redraw_pts != kNoTimestamp && OffsetLocked(redraw_pts) == offset;
  }
  const int64_t passes = offset - item_base_;
  return passes ? passes / loop_length_ : 0;
}

void LoopTimeline::PublishMapLocked() {
  const LoopMap map = CurrentMapLocked();
  std::lock_guard<std::mutex> lock(map_mutex_);
  published_map_ = map;
}

void LoopTimeline::ResetLocked() {
  item_base_ = 0;
  loops_ = 0;
  loop_start_ = 0;
  loop_length_ = 0;
  loop_end_ = kNoTimestamp;
  join_at_ = kNoTimestamp;
  join_base_ = 0;
  spans_.clear();
  PublishMapLocked();
}

void LoopTimeline::SetLoopSpanLocked(const LoopSpan& span) {
  loop_start_ = span.start;
  loop_length_ = span.length;
  PublishMapLocked();
}

int64_t LoopTimeline::AdvanceLoopPassLocked() {
  ++loops_;
  PublishMapLocked();
  return loops_;
}

int64_t LoopTimeline::ApplyLoopEndLocked(bool looping, int64_t now) {
  loop_end_ = kNoTimestamp;
  int64_t end = kNoTimestamp;
  if (!looping && loops_ > 0) {
    const int64_t pass = (OffsetLocked(now) - item_base_) / loop_length_;
    if (loops_ > pass) {
      end = item_base_ + loop_start_ + (pass + 1) * loop_length_;
    }
  }
  loop_end_ = end;
  PublishMapLocked();
  return end;
}

void LoopTimeline::BeginJoinLocked(int64_t join_at, int64_t join_base) {
  join_at_ = join_at;
  join_base_ = join_base;
  spans_.clear();
  PublishMapLocked();
}

void LoopTimeline::CrossJoinLocked() {
  item_base_ = join_base_;
  loops_ = 0;
  loop_start_ = 0;
  loop_length_ = 0;
  loop_end_ = kNoTimestamp;
  join_at_ = kNoTimestamp;
  join_base_ = 0;
  PublishMapLocked();
}

void LoopTimeline::CancelJoinLocked() {
  join_at_ = kNoTimestamp;
  join_base_ = 0;
  spans_.clear();
  PublishMapLocked();
}

void LoopTimeline::ApplySeekLocked(bool resync, int64_t loops) {
  loops_ = loops;
  if (!resync) {
    item_base_ = 0;
  }
  loop_end_ = kNoTimestamp;
  PublishMapLocked();
}

}  // namespace lychee
