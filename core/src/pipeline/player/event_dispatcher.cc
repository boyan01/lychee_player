#include "pipeline/player/event_dispatcher.h"

namespace lychee {

void EventDispatcher::SetCallback(Callback callback, void* user_data) {
  std::unique_lock<std::mutex> lock(mutex_);
  callback_ = callback;
  user_data_ = user_data;
  // Wait only for the call in flight, even if the new callback gets the
  // next event before this thread wakes. From inside, do not wait for self.
  if (dispatching_ && std::this_thread::get_id() != dispatch_thread_) {
    const uint64_t dispatched = dispatched_events_;
    condition_.wait(
        lock, [this, dispatched] { return dispatched_events_ != dispatched; });
  }
}

void EventDispatcher::Post(PlayerEvent type, int64_t arg0, int64_t arg1) {
  std::lock_guard<std::mutex> lock(mutex_);
  events_.push_back({type, arg0, arg1});
}

void EventDispatcher::Clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  events_.clear();
}

bool EventDispatcher::HasPending() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !events_.empty();
}

bool EventDispatcher::IsBusy() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !events_.empty() || dispatching_;
}

void EventDispatcher::Dispatch() {
  std::vector<Event> events;
  std::unique_lock<std::mutex> lock(mutex_);
  events.swap(events_);
  for (const Event& event : events) {
    const Callback callback = callback_;
    if (!callback) {
      break;
    }
    void* const user_data = user_data_;
    dispatching_ = true;
    dispatch_thread_ = std::this_thread::get_id();
    lock.unlock();
    callback(user_data, static_cast<int32_t>(event.type), event.arg0,
             event.arg1);
    lock.lock();
    dispatching_ = false;
    dispatch_thread_ = std::thread::id();
    ++dispatched_events_;
    condition_.notify_all();
  }
}

}  // namespace lychee
