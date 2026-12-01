#ifndef LYCHEE_PIPELINE_PLAYER_EVENT_DISPATCHER_H_
#define LYCHEE_PIPELINE_PLAYER_EVENT_DISPATCHER_H_

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace lychee {

// Values match lychee_event_type.
enum class PlayerEvent {
  kStateChanged = 1,
  kPlayingChanged = 2,
  kMediaInfo = 3,
  kVideoSizeChanged = 4,
  kSeekCompleted = 5,
  kError = 6,
  kTracksChanged = 7,
  kSubtitleChanged = 8,
  kSubtitleAdded = 9,
  kVariantChanged = 10,
  kItemChanged = 11,
};

// Queues and dispatches player events to a caller-supplied callback, waiting
// for any in-flight invocation to finish when the callback is replaced from
// another thread.
//
// Concurrency and lock ordering:
// - Post(), Clear(), HasPending(), and IsBusy() are safe to call under
//   Player::mutex_; Dispatch() must run without Player::mutex_ held.
// - Lock order is strictly Player::mutex_ -> mutex_, never reversed.
class EventDispatcher {
 public:
  using Callback = void (*)(void* user_data,
                            int32_t type,
                            int64_t arg0,
                            int64_t arg1);

  // Replaces the callback and returns once no thread is inside the previous
  // callback (unless called from the thread currently dispatching).
  void SetCallback(Callback callback, void* user_data);

  void Post(PlayerEvent type, int64_t arg0 = 0, int64_t arg1 = 0);
  void Clear();

  bool HasPending() const;
  bool IsBusy() const;

  void Dispatch();

 private:
  struct Event {
    PlayerEvent type;
    int64_t arg0;
    int64_t arg1;
  };

  mutable std::mutex mutex_;
  std::condition_variable condition_;
  Callback callback_ = nullptr;
  void* user_data_ = nullptr;
  std::vector<Event> events_;
  bool dispatching_ = false;
  std::thread::id dispatch_thread_;
  uint64_t dispatched_events_ = 0;
};

}  // namespace lychee

#endif  // LYCHEE_PIPELINE_PLAYER_EVENT_DISPATCHER_H_
