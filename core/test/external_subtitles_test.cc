#include "pipeline/player/external_subtitles.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "base/time.h"
#include "test.h"

namespace lychee {
namespace {

constexpr int64_t kSecond = kMicrosPerSecond;

constexpr const char* kSampleSrt =
    "1\n"
    "00:00:01,000 --> 00:00:02,500\n"
    "Hello world\n"
    "\n"
    "2\n"
    "00:00:03,000 --> 00:00:04,500\n"
    "Second line\n";

constexpr const char* kSampleVtt =
    "WEBVTT\n"
    "\n"
    "00:00:00.500 --> 00:00:01.500\n"
    "Hello vtt\n";

class StringDataSource : public DataSource {
 public:
  explicit StringDataSource(std::string bytes) : bytes_(std::move(bytes)) {}

  int64_t Read(int64_t offset, uint8_t* data, size_t size) override {
    if (offset < 0 || static_cast<size_t>(offset) >= bytes_.size()) {
      return 0;
    }
    const size_t available = bytes_.size() - static_cast<size_t>(offset);
    const size_t n = std::min(size, available);
    std::memcpy(data, bytes_.data() + offset, n);
    return static_cast<int64_t>(n);
  }

  int64_t size() const override { return static_cast<int64_t>(bytes_.size()); }
  std::string error() const override { return ""; }

 private:
  std::string bytes_;
};

class RepeatedChunkDataSource : public DataSource {
 public:
  explicit RepeatedChunkDataSource(size_t total_bytes)
      : total_bytes_(total_bytes) {}

  int64_t Read(int64_t offset, uint8_t* data, size_t size) override {
    if (offset < 0 || static_cast<size_t>(offset) >= total_bytes_) {
      return 0;
    }
    const size_t available = total_bytes_ - static_cast<size_t>(offset);
    const size_t n = std::min(size, available);
    std::memset(data, 'a', n);
    return static_cast<int64_t>(n);
  }

  int64_t size() const override { return static_cast<int64_t>(total_bytes_); }
  std::string error() const override { return ""; }

 private:
  size_t total_bytes_;
};

struct BlockState {
  std::mutex mutex;
  std::condition_variable cv;
  bool read_started = false;
  bool interrupted = false;
};

class BlockingDataSource : public DataSource {
 public:
  explicit BlockingDataSource(std::shared_ptr<BlockState> state)
      : state_(std::move(state)) {}

  int64_t Read(int64_t /*offset*/,
               uint8_t* /*data*/,
               size_t /*size*/) override {
    std::unique_lock<std::mutex> lock(state_->mutex);
    state_->read_started = true;
    state_->cv.notify_all();
    state_->cv.wait(lock, [&] { return state_->interrupted; });
    return -1;
  }

  void Interrupt() override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->interrupted = true;
    state_->cv.notify_all();
  }

  bool interrupted() const override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->interrupted;
  }

  int64_t size() const override { return -1; }
  std::string error() const override { return "interrupted"; }

 private:
  std::shared_ptr<BlockState> state_;
};

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(ExternalSubtitleManager, LoadsParsesAndQueriesCuesByTime) {
  std::mutex opener_mutex;
  std::map<std::string, std::string> seen_headers;
  ExternalSubtitleManager manager(
      [&](const std::string& url, std::string* error,
          const std::string& headers) -> std::unique_ptr<DataSource> {
        {
          std::lock_guard<std::mutex> lock(opener_mutex);
          seen_headers[url] = headers;
        }
        if (url == "mem://subs.srt") {
          return std::make_unique<StringDataSource>(kSampleSrt);
        }
        if (url == "mem://subs.vtt") {
          return std::make_unique<StringDataSource>(kSampleVtt);
        }
        *error = "not found";
        return nullptr;
      });

  std::mutex done_mutex;
  std::condition_variable done_cv;
  int completed = 0;
  std::vector<ExternalSubtitleManager::CommitStatus> statuses;

  auto on_complete = [&](ExternalSubtitleManager::LoadResult result) {
    const auto status = manager.CommitLoad(std::move(result));
    std::lock_guard<std::mutex> lock(done_mutex);
    statuses.push_back(status);
    completed++;
    done_cv.notify_all();
  };

  const int srt_stream = manager.StartLoad(
      {"mem://subs.srt", "en", "English", "", "X-Token: abc\r\n", true},
      on_complete);
  const int vtt_stream = manager.StartLoad(
      {"mem://subs.vtt", "fr", "French", "", "", false}, on_complete);

  EXPECT_EQ(srt_stream, ExternalSubtitleManager::kFirstStreamId);
  EXPECT_EQ(vtt_stream, ExternalSubtitleManager::kFirstStreamId + 1);
  EXPECT_TRUE(ExternalSubtitleManager::IsExternalStream(srt_stream));
  EXPECT_TRUE(!ExternalSubtitleManager::IsExternalStream(0));
  EXPECT_TRUE(!ExternalSubtitleManager::IsExternalStream(-1));

  {
    std::unique_lock<std::mutex> lock(done_mutex);
    done_cv.wait(lock, [&] { return completed == 2; });
  }
  EXPECT_TRUE(!manager.HasPendingLoads());
  {
    std::lock_guard<std::mutex> lock(opener_mutex);
    EXPECT_EQ(seen_headers["mem://subs.srt"], "X-Token: abc\r\n");
    EXPECT_EQ(seen_headers["mem://subs.vtt"], "");
  }
  EXPECT_EQ(statuses.size(), size_t{2});
  if (statuses.size() == 2) {
    EXPECT_TRUE(statuses[0] == ExternalSubtitleManager::CommitStatus::kAdded);
    EXPECT_TRUE(statuses[1] == ExternalSubtitleManager::CommitStatus::kAdded);
  }

  EXPECT_TRUE(manager.Contains(srt_stream));
  EXPECT_TRUE(manager.Contains(vtt_stream));
  EXPECT_TRUE(!manager.Contains(srt_stream + 10));

  std::vector<int> ids;
  manager.AppendStreamIds(&ids);
  EXPECT_EQ(ids.size(), size_t{2});
  if (ids.size() == 2) {
    EXPECT_EQ(ids[0], srt_stream);
    EXPECT_EQ(ids[1], vtt_stream);
  }

  ExternalSubtitleInfo info;
  EXPECT_TRUE(manager.GetTrackInfo(srt_stream, &info));
  EXPECT_EQ(info.stream_id, srt_stream);
  EXPECT_EQ(info.codec, "subrip");
  EXPECT_EQ(info.language, "en");
  EXPECT_EQ(info.title, "English");

  EXPECT_TRUE(manager.GetTrackInfo(vtt_stream, &info));
  EXPECT_EQ(info.codec, "webvtt");
  EXPECT_EQ(info.language, "fr");
  EXPECT_EQ(info.title, "French");

  EXPECT_TRUE(!manager.GetTrackInfo(999, &info));

  // Query cues by timestamp via TextAt(), ImagesAt(), and ImagesKeyAt().
  EXPECT_EQ(manager.TextAt(srt_stream, 500 * kMicrosPerMilli), "");
  EXPECT_EQ(manager.TextAt(srt_stream, 1500 * kMicrosPerMilli), "Hello world");
  EXPECT_EQ(manager.TextAt(srt_stream, 2700 * kMicrosPerMilli), "");
  EXPECT_EQ(manager.TextAt(srt_stream, 3500 * kMicrosPerMilli), "Second line");
  EXPECT_EQ(manager.TextAt(vtt_stream, 1 * kSecond), "Hello vtt");
  EXPECT_EQ(manager.TextAt(999, 1 * kSecond), "");
  EXPECT_TRUE(manager.ImagesAt(srt_stream, 1500 * kMicrosPerMilli, 1280, 720,
                               1280, 720) == nullptr);
  EXPECT_EQ(manager.ImagesKeyAt(srt_stream, 1500 * kMicrosPerMilli), 0u);
  EXPECT_TRUE(manager.ImagesAt(999, 1 * kSecond, 1280, 720, 1280, 720) ==
              nullptr);
  EXPECT_EQ(manager.ImagesKeyAt(999, 1 * kSecond), 0u);

  manager.CancelAndJoin();
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(ExternalSubtitleManager, MonotonicStreamIdsAcrossSessionsAndRestore) {
  ExternalSubtitleManager manager([](const std::string& /*url*/,
                                     std::string* /*error*/,
                                     const std::string& /*headers*/) {
    return std::make_unique<StringDataSource>(kSampleSrt);
  });

  const int first = manager.StartLoad({"mem://a.srt", "en", "A", "", "", true});
  manager.JoinLoads();
  EXPECT_EQ(first, ExternalSubtitleManager::kFirstStreamId);
  EXPECT_TRUE(manager.Contains(first));

  // TakeTracks() + RestoreTracks() preserves tracks across source switches.
  ExternalSubtitleManager::SavedTracks saved = manager.TakeTracks();
  EXPECT_TRUE(!saved.empty());
  EXPECT_TRUE(!manager.Contains(first));
  manager.RestoreTracks(std::move(saved));
  EXPECT_TRUE(manager.Contains(first));
  EXPECT_EQ(manager.TextAt(first, 1500 * kMicrosPerMilli), "Hello world");

  // ClearTracks() and CancelAndJoin() never reset the monotonic id counter.
  manager.ClearTracks();
  EXPECT_TRUE(!manager.Contains(first));
  manager.CancelAndJoin();

  const int second =
      manager.StartLoad({"mem://b.srt", "en", "B", "", "", true});
  const int third = manager.StartLoad({"mem://c.srt", "en", "C", "", "", true});
  manager.JoinLoads();
  EXPECT_EQ(second, ExternalSubtitleManager::kFirstStreamId + 1);
  EXPECT_EQ(third, ExternalSubtitleManager::kFirstStreamId + 2);
  EXPECT_TRUE(manager.Contains(second));
  EXPECT_TRUE(manager.Contains(third));
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(ExternalSubtitleManager, InterruptsInFlightLoadAndJoinsCleanly) {
  auto block_state = std::make_shared<BlockState>();
  std::atomic<bool> serve_blocking{true};
  ExternalSubtitleManager manager(
      [&](const std::string& /*url*/, std::string* /*error*/,
          const std::string& /*headers*/) -> std::unique_ptr<DataSource> {
        if (serve_blocking.load()) {
          return std::make_unique<BlockingDataSource>(block_state);
        }
        return std::make_unique<StringDataSource>(kSampleVtt);
      });

  // Mirror Player's lock ordering: caller_mutex -> manager internal mutex.
  std::mutex caller_mutex;
  bool quit = false;
  ExternalSubtitleManager::CommitStatus observed_status =
      ExternalSubtitleManager::CommitStatus::kAdded;

  int cancelled_stream = -1;
  {
    std::lock_guard<std::mutex> lock(caller_mutex);
    cancelled_stream = manager.StartLoad(
        {"mem://slow.srt", "en", "Slow", "", "", true},
        [&](ExternalSubtitleManager::LoadResult result) {
          std::lock_guard<std::mutex> cb_lock(caller_mutex);
          observed_status = manager.CommitLoad(std::move(result), quit);
        });
  }
  EXPECT_EQ(cancelled_stream, ExternalSubtitleManager::kFirstStreamId);
  EXPECT_TRUE(manager.HasPendingLoads());

  // Wait until the worker is blocked inside DataSource::Read().
  {
    std::unique_lock<std::mutex> lock(block_state->mutex);
    block_state->cv.wait(lock, [&] { return block_state->read_started; });
  }

  // Phase 1 under caller_mutex: set quit and interrupt active sources.
  {
    std::lock_guard<std::mutex> lock(caller_mutex);
    quit = true;
    manager.InterruptLoads();
    // New loads are rejected while stopping.
    EXPECT_EQ(manager.StartLoad({"mem://late.srt", "", "", "", "", true}), -1);
  }

  // Phase 2 without caller_mutex: join the worker without deadlock.
  manager.JoinLoads();

  EXPECT_TRUE(block_state->interrupted);
  EXPECT_TRUE(observed_status ==
              ExternalSubtitleManager::CommitStatus::kCancelled);
  EXPECT_TRUE(!manager.HasPendingLoads());
  EXPECT_TRUE(!manager.Contains(cancelled_stream));

  // After JoinLoads(), the manager accepts new loads and keeps monotonic ids.
  serve_blocking.store(false);
  const int next_stream =
      manager.StartLoad({"mem://after.vtt", "en", "After", "", "", true});
  manager.JoinLoads();
  EXPECT_EQ(next_stream, ExternalSubtitleManager::kFirstStreamId + 1);
  EXPECT_TRUE(manager.Contains(next_stream));
  EXPECT_EQ(manager.TextAt(next_stream, 1 * kSecond), "Hello vtt");
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(ExternalSubtitleManager, RejectsEmptyOpenErrorInvalidAndOversizedFiles) {
  ExternalSubtitleManager manager(
      [](const std::string& url, std::string* error,
         const std::string& /*headers*/) -> std::unique_ptr<DataSource> {
        if (url == "mem://missing.srt") {
          *error = "no such file";
          return nullptr;
        }
        if (url == "mem://garbage.dat") {
          return std::make_unique<StringDataSource>("not a subtitle file");
        }
        if (url == "mem://huge.srt") {
          return std::make_unique<RepeatedChunkDataSource>(
              ExternalSubtitleManager::kMaxFileBytes + 1);
        }
        return nullptr;
      });

  EXPECT_EQ(manager.StartLoad({"", "", "", "", "", true}), -1);

  std::mutex mu;
  std::vector<ExternalSubtitleManager::CommitStatus> statuses;
  auto record = [&](ExternalSubtitleManager::LoadResult result) {
    const auto status = manager.CommitLoad(std::move(result));
    std::lock_guard<std::mutex> lock(mu);
    statuses.push_back(status);
  };

  const int s1 =
      manager.StartLoad({"mem://missing.srt", "", "", "", "", true}, record);
  const int s2 =
      manager.StartLoad({"mem://garbage.dat", "", "", "", "", true}, record);
  const int s3 =
      manager.StartLoad({"mem://huge.srt", "", "", "", "", true}, record);
  manager.JoinLoads();

  EXPECT_EQ(s1, ExternalSubtitleManager::kFirstStreamId);
  EXPECT_EQ(s2, ExternalSubtitleManager::kFirstStreamId + 1);
  EXPECT_EQ(s3, ExternalSubtitleManager::kFirstStreamId + 2);
  EXPECT_TRUE(!manager.HasPendingLoads());
  EXPECT_TRUE(!manager.Contains(s1));
  EXPECT_TRUE(!manager.Contains(s2));
  EXPECT_TRUE(!manager.Contains(s3));
  EXPECT_EQ(statuses.size(), size_t{3});
  for (const auto status : statuses) {
    EXPECT_TRUE(status == ExternalSubtitleManager::CommitStatus::kFailed);
  }
}

}  // namespace
}  // namespace lychee
