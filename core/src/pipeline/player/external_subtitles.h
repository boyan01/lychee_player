#ifndef LYCHEE_PIPELINE_PLAYER_EXTERNAL_SUBTITLES_H_
#define LYCHEE_PIPELINE_PLAYER_EXTERNAL_SUBTITLES_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "media/data_source.h"
#include "pipeline/subtitle_renderer.h"

namespace lychee {

// Metadata of a loaded external subtitle track (Player::AddSubtitle()).
struct ExternalSubtitleInfo {
  int stream_id = -1;
  std::string codec;
  std::string language;
  std::string title;
};

// Owns external subtitle tracks added alongside the open media, their
// background loading threads, in-flight DataSource interruption, and the
// monotonic stream-id allocator.
//
// Concurrency and lock ordering:
// - ExternalSubtitleManager has its own internal |mutex_|. When used from
//   Player, lock ordering is strictly Player::mutex_ -> mutex_.
// - Background load workers never hold |mutex_| while opening/reading/parsing,
//   and never hold |mutex_| while invoking |CompletionCallback|.
// - Teardown uses a two-phase protocol so callers never join a worker thread
//   while holding their own lock:
//     1. InterruptLoads() (may run under Player::mutex_) marks loads as
//        stopping and interrupts every in-flight DataSource.
//     2. JoinLoads() (must run WITHOUT Player::mutex_) swaps out the worker
//        threads, joins them unlocked, and re-arms the manager for new loads.
// - |next_stream_id_| is never reset across opens, TakeTracks() or
//   ClearTracks(), so events from an earlier media never collide with a new
//   one.
class ExternalSubtitleManager {
 private:
  struct Track {
    // Holds the file's cues; it has no decoder.
    std::unique_ptr<SubtitleRenderer> renderer;
    std::string codec;
    std::string language;
    std::string title;
  };

 public:
  // Stream ids of added subtitle tracks, past any container's.
  static constexpr int kFirstStreamId = 1 << 20;
  static constexpr size_t kMaxFileBytes = 16 << 20;

  enum class CommitStatus {
    kAdded,
    kFailed,
    kCancelled,
  };

  using InputOpener =
      std::function<std::unique_ptr<DataSource>(const std::string& url,
                                                std::string* error,
                                                const std::string& headers)>;

  struct LoadRequest {
    std::string url;
    std::string language;
    std::string title;
    std::string encoding;
    std::string headers;
    bool select = true;
  };

  // Move-only bundle of loaded tracks, allowing callers to preserve tracks
  // across a source switch or drop them after releasing their own lock.
  class SavedTracks {
   public:
    SavedTracks() = default;
    SavedTracks(SavedTracks&&) noexcept = default;
    SavedTracks& operator=(SavedTracks&&) noexcept = default;
    SavedTracks(const SavedTracks&) = delete;
    SavedTracks& operator=(const SavedTracks&) = delete;

    bool empty() const { return tracks_.empty(); }

   private:
    friend class ExternalSubtitleManager;
    std::map<int, Track> tracks_;
  };

  // Produced off-lock by a background load worker and finalized via
  // CommitLoad(), typically under the caller's mutex so pending-count updates,
  // track insertion, selection, and event posting remain atomic.
  class LoadResult {
   public:
    LoadResult() = default;
    LoadResult(LoadResult&&) noexcept = default;
    LoadResult& operator=(LoadResult&&) noexcept = default;
    LoadResult(const LoadResult&) = delete;
    LoadResult& operator=(const LoadResult&) = delete;

    int stream_id() const { return stream_id_; }
    bool select() const { return select_; }

   private:
    friend class ExternalSubtitleManager;
    int stream_id_ = -1;
    bool select_ = false;
    std::string url_;
    std::string error_;
    size_t cue_count_ = 0;
    Track track_;
  };

  // Invoked on the worker thread with no internal lock held. When supplied,
  // the callback must pass |result| to CommitLoad() so the pending load count
  // is decremented.
  using CompletionCallback = std::function<void(LoadResult)>;

  ExternalSubtitleManager();
  explicit ExternalSubtitleManager(InputOpener opener);
  ~ExternalSubtitleManager();

  ExternalSubtitleManager(const ExternalSubtitleManager&) = delete;
  ExternalSubtitleManager& operator=(const ExternalSubtitleManager&) = delete;

  static constexpr bool IsExternalStream(int stream_id) {
    return stream_id >= kFirstStreamId;
  }

  // Starts a background thread to load and parse |request|. Returns the
  // allocated stream id (monotonically increasing across sessions), or -1 if
  // |request.url| is empty or loads are currently stopping.
  // If |on_complete| is empty, the worker commits the result itself.
  int StartLoad(LoadRequest request, CompletionCallback on_complete = {});

  // Finalizes a worker's |result|: decrements the pending load count, logs
  // success or failure, and inserts the track unless |cancelled| or stopping.
  CommitStatus CommitLoad(LoadResult result, bool cancelled = false);

  // Phase 1 of teardown: marks loads as stopping and interrupts all active
  // DataSources. Safe to call under Player::mutex_.
  void InterruptLoads();

  // Phase 2 of teardown: joins all spawned load threads without holding any
  // lock, then clears the stopping flag for subsequent sessions.
  // Must NOT be called while holding Player::mutex_.
  void JoinLoads();

  // Convenience for standalone callers: InterruptLoads() followed by
  // JoinLoads().
  void CancelAndJoin();

  // Removes and returns all loaded tracks (for SwitchSource preservation or
  // off-lock destruction in StopPipeline/AdvanceToNext). Does not reset the
  // monotonic stream-id counter.
  SavedTracks TakeTracks();

  // Replaces loaded tracks with |saved| (after SwitchSource's StopPipeline).
  void RestoreTracks(SavedTracks saved);

  // Clears loaded tracks in place. Does not reset the monotonic stream-id
  // counter.
  void ClearTracks();

  bool HasPendingLoads() const;
  bool Contains(int stream_id) const;

  // Appends all loaded external stream ids in ascending order.
  void AppendStreamIds(std::vector<int>* out) const;

  // Fills |info| for |stream_id| if present.
  bool GetTrackInfo(int stream_id, ExternalSubtitleInfo* info) const;

  // Returns the cue text showing for |stream_id| at |time|, or empty if none.
  std::string TextAt(int stream_id, int64_t time) const;

  // Returns the subtitle pictures showing for |stream_id| at |time| on a
  // |width| x |height| canvas (0 for |video_width| x |video_height|), or null.
  std::shared_ptr<const SubtitleImages> ImagesAt(int stream_id,
                                                 int64_t time,
                                                 int width,
                                                 int height,
                                                 int video_width,
                                                 int video_height) const;

  // Returns the key identifying the subtitle pictures showing for |stream_id|
  // at |time|, or 0 if none.
  uint64_t ImagesKeyAt(int stream_id, int64_t time) const;

 private:
  void LoadWorker(int stream_id,
                  LoadRequest request,
                  const CompletionCallback& on_complete);

  InputOpener opener_;

  mutable std::mutex mutex_;
  std::map<int, Track> tracks_;
  // Not reset by an open, so that a binding never takes the event of an
  // earlier media's request for one of its own.
  int next_stream_id_ = kFirstStreamId;
  std::vector<std::thread> load_threads_;
  int pending_loads_ = 0;
  std::set<DataSource*> active_sources_;
  bool stopping_ = false;
};

}  // namespace lychee

#endif  // LYCHEE_PIPELINE_PLAYER_EXTERNAL_SUBTITLES_H_
