#include "pipeline/player/event_dispatcher.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "test.h"

namespace lychee {
namespace {

struct RecordedEvent {
  int32_t type = 0;
  int64_t arg0 = 0;
  int64_t arg1 = 0;
};

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(EventDispatcher, PostsDispatchesAndClearsInOrder) {
  EventDispatcher dispatcher;
  std::vector<RecordedEvent> seen;
  dispatcher.SetCallback(
      [](void* user_data, int32_t type, int64_t arg0, int64_t arg1) {
        static_cast<std::vector<RecordedEvent>*>(user_data)->push_back(
            {type, arg0, arg1});
      },
      &seen);

  EXPECT_TRUE(!dispatcher.HasPending());
  EXPECT_TRUE(!dispatcher.IsBusy());

  dispatcher.Post(PlayerEvent::kStateChanged, 1, 0);
  dispatcher.Post(PlayerEvent::kVideoSizeChanged, 1280, 720);
  EXPECT_TRUE(dispatcher.HasPending());
  EXPECT_TRUE(dispatcher.IsBusy());

  dispatcher.Dispatch();
  EXPECT_TRUE(!dispatcher.HasPending());
  EXPECT_TRUE(!dispatcher.IsBusy());
  EXPECT_EQ(seen.size(), size_t{2});
  if (seen.size() == 2) {
    EXPECT_EQ(seen[0].type, static_cast<int32_t>(PlayerEvent::kStateChanged));
    EXPECT_EQ(seen[0].arg0, 1);
    EXPECT_EQ(seen[1].type,
              static_cast<int32_t>(PlayerEvent::kVideoSizeChanged));
    EXPECT_EQ(seen[1].arg0, 1280);
    EXPECT_EQ(seen[1].arg1, 720);
  }

  dispatcher.Post(PlayerEvent::kError, 2, 404);
  dispatcher.Clear();
  EXPECT_TRUE(!dispatcher.HasPending());
  dispatcher.Dispatch();
  EXPECT_EQ(seen.size(), size_t{2});
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(EventDispatcher, SetCallbackWaitsForInFlightCallFromOtherThread) {
  struct State {
    std::mutex mutex;
    std::condition_variable cv;
    bool in_callback = false;
    bool release = false;
    std::atomic<int> calls{0};
  } state;

  EventDispatcher dispatcher;
  dispatcher.SetCallback(
      [](void* user_data, int32_t /*type*/, int64_t /*arg0*/,
         int64_t /*arg1*/) {
        auto* s = static_cast<State*>(user_data);
        std::unique_lock<std::mutex> lock(s->mutex);
        s->in_callback = true;
        s->cv.notify_all();
        s->cv.wait(lock, [s] { return s->release; });
        s->calls.fetch_add(1);
      },
      &state);

  dispatcher.Post(PlayerEvent::kMediaInfo, 1000);
  dispatcher.Post(PlayerEvent::kPlayingChanged, 1);

  std::thread worker([&] { dispatcher.Dispatch(); });
  {
    std::unique_lock<std::mutex> lock(state.mutex);
    state.cv.wait(lock, [&] { return state.in_callback; });
  }
  EXPECT_TRUE(dispatcher.IsBusy());

  std::atomic<bool> cleared{false};
  std::thread clearer([&] {
    dispatcher.SetCallback(nullptr, nullptr);
    cleared.store(true);
  });

  // Give SetCallback a moment to reach its wait before releasing the callback.
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_TRUE(!cleared.load());

  {
    std::lock_guard<std::mutex> lock(state.mutex);
    state.release = true;
  }
  state.cv.notify_all();
  clearer.join();
  worker.join();

  EXPECT_TRUE(cleared.load());
  // Clearing the callback stops the second queued event from invoking the old
  // callback.
  EXPECT_EQ(state.calls.load(), 1);
  EXPECT_TRUE(!dispatcher.IsBusy());
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(EventDispatcher, SetCallbackInsideCallbackDoesNotDeadlock) {
  struct Context {
    EventDispatcher* dispatcher = nullptr;
    int calls = 0;
  };
  Context ctx;
  EventDispatcher dispatcher;
  ctx.dispatcher = &dispatcher;

  dispatcher.SetCallback(
      [](void* user_data, int32_t /*type*/, int64_t /*arg0*/,
         int64_t /*arg1*/) {
        auto* c = static_cast<Context*>(user_data);
        c->calls++;
        c->dispatcher->SetCallback(nullptr, nullptr);
      },
      &ctx);

  dispatcher.Post(PlayerEvent::kStateChanged, 2);
  dispatcher.Dispatch();
  EXPECT_EQ(ctx.calls, 1);
}

}  // namespace
}  // namespace lychee
