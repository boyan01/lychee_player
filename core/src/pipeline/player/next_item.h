#ifndef LYCHEE_PIPELINE_PLAYER_NEXT_ITEM_H_
#define LYCHEE_PIPELINE_PLAYER_NEXT_ITEM_H_

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "base/time.h"
#include "media/demuxer.h"
#include "pipeline/subtitle_renderer.h"

namespace lychee {

// Checks whether |next|'s initial tracks can reuse the decoders currently
// playing |current|'s |video_stream| and |audio_stream| after a drain/flush.
bool CanContinueGaplessly(const MediaInfo& current,
                          int video_stream,
                          int audio_stream,
                          const MediaInfo& next,
                          int next_video,
                          std::string* why);

// SetNext()'s item, opening on its own thread.
struct NextItem {
  std::string url;
  std::unique_ptr<Demuxer> demuxer;
  std::thread thread;
  // Guarded by NextItemLoader::mutex_: the open returned, and how.
  bool done = false;
  bool ok = false;
  std::string error;
  // NextItemLoader::serial_ when it was set.
  uint64_t serial = 0;
};

// The next item joined at the end of the input, until the clock reaches it
// (Player::CrossLocked()) or a seek takes it back (Player::UnjoinLocked()).
struct JoinedItem {
  std::unique_ptr<NextItem> item;
  // The item playing until |at|, whose demuxer |demuxer_| replaced.
  std::unique_ptr<Demuxer> previous;
  MediaInfo info;
  // Read ahead on this item's timeline, published when the clock crosses.
  std::deque<std::pair<int64_t, int>> variant_switches;
  int video_stream = -1;
  int audio_stream = -1;
  std::map<int, std::unique_ptr<SubtitleRenderer>> subtitles;
  // Media time it starts at, and its |item_base_|.
  int64_t at = kNoTimestamp;
  int64_t base = 0;
};

// Manages background opening, cancellation, compatibility checks, and
// seek-back restoration of the next playlist item.
//
// Concurrency and lock ordering:
// - Lock order is strictly Player::mutex_ -> mutex_, never reversed.
// - Worker threads never hold |mutex_| while opening or invoking |on_ready|,
//   and Drop() aborts and joins without holding any lock.
class NextItemLoader {
 public:
  enum class Status { kNone, kOpening, kDone };
  enum class JoinCheck { kNone, kOpening, kFailed, kIncompatible, kReady };

  using VideoPicker =
      std::function<int(const MediaInfo& info,
                        const std::vector<VariantInfo>& variants)>;

  explicit NextItemLoader(std::function<void()> on_ready = {});
  ~NextItemLoader();

  NextItemLoader(const NextItemLoader&) = delete;
  NextItemLoader& operator=(const NextItemLoader&) = delete;

  // Starts opening |url| with |demuxer| under |max_bitrate|, dropping any
  // previous item first.
  void Set(const std::string& url,
           std::unique_ptr<Demuxer> demuxer,
           int64_t max_bitrate);
  // Cancels any pending next item and invalidates in-flight restorations.
  void Clear();
  // Takes any pending next item and bumps the serial so callers can drop it
  // outside their own lock via Drop().
  std::unique_ptr<NextItem> TakeAndInvalidate();

  Status status() const;
  void SetMaxBitrate(int64_t bitrate);

  // If a ready next item can continue gaplessly from |current|, moves it to
  // |*out| with its chosen |*next_video| and |*next_audio| and returns kReady.
  JoinCheck TryTakeForJoin(const MediaInfo& current,
                           int video_stream,
                           int audio_stream,
                           const VideoPicker& pick_video,
                           std::unique_ptr<NextItem>* out,
                           int* next_video,
                           int* next_audio);

  // Takes the next item if its background open has finished.
  std::unique_ptr<NextItem> TakeIfDone();

  // Seeks an unjoined |item| back to its start and puts it back unless a
  // newer Set() or Clear() ran since.
  void RewindAndRestore(std::unique_ptr<NextItem> item);

  static void Drop(std::unique_ptr<NextItem> item);

 private:
  const std::function<void()> on_ready_;
  mutable std::mutex mutex_;
  std::unique_ptr<NextItem> next_;
  uint64_t serial_ = 0;
};

}  // namespace lychee

#endif  // LYCHEE_PIPELINE_PLAYER_NEXT_ITEM_H_
