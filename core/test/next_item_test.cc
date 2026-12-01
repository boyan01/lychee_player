#include "pipeline/player/next_item.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "test.h"

namespace lychee {
namespace {

MediaInfo MakeMediaInfo(bool seekable,
                        VideoCodec video_codec,
                        int width,
                        int height,
                        AudioCodec audio_codec,
                        int sample_rate) {
  MediaInfo info;
  info.seekable = seekable;
  if (video_codec != VideoCodec::kUnknown) {
    StreamInfo v;
    v.index = 0;
    v.type = MediaType::kVideo;
    v.video.codec = video_codec;
    v.video.codec_name = VideoCodecName(video_codec);
    v.video.width = width;
    v.video.height = height;
    info.streams.push_back(v);
    info.default_video_stream = 0;
  }
  if (audio_codec != AudioCodec::kUnknown) {
    StreamInfo a;
    a.index = static_cast<int>(info.streams.size());
    a.type = MediaType::kAudio;
    a.audio.codec = audio_codec;
    a.audio.codec_name = AudioCodecName(audio_codec);
    a.audio.sample_rate = sample_rate;
    a.audio.channels = 2;
    info.default_audio_stream = a.index;
    info.streams.push_back(a);
  }
  return info;
}

class FakeDemuxer : public Demuxer {
 public:
  FakeDemuxer(MediaInfo info, bool ok, bool block_open = false)
      : info_(std::move(info)), ok_(ok), block_open_(block_open) {}

  const char* name() const override { return "fake"; }
  bool Open(const std::string& /*url*/, std::string* error) override {
    if (block_open_) {
      std::unique_lock<std::mutex> lock(mutex_);
      opening_ = true;
      cv_.notify_all();
      cv_.wait(lock, [this] { return aborted_; });
      *error = "aborted";
      return false;
    }
    if (!ok_) {
      *error = "open failed";
    }
    return ok_;
  }
  const MediaInfo& media_info() const override { return info_; }
  void SetEnabledStreams(const std::vector<int>& /*stream_indices*/) override {}
  DemuxerReadResult Read(EncodedPacket* /*packet*/) override {
    return DemuxerReadResult::kEndOfStream;
  }
  bool Seek(int64_t time) override {
    seek_count++;
    last_seek = time;
    return seek_ok;
  }
  void Interrupt() override {}
  void Abort() override {
    std::lock_guard<std::mutex> lock(mutex_);
    aborted_ = true;
    cv_.notify_all();
  }
  std::string error() const override { return ok_ ? "" : "open failed"; }
  void SetVariantPolicy(int /*pinned*/, int64_t max_bandwidth) override {
    last_max_bandwidth = max_bandwidth;
  }

  void WaitUntilOpening() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] { return opening_; });
  }

  std::atomic<int64_t> last_max_bandwidth{0};
  std::atomic<int> seek_count{0};
  std::atomic<int64_t> last_seek{-1};
  bool seek_ok = true;

 private:
  MediaInfo info_;
  bool ok_;
  bool block_open_;
  std::mutex mutex_;
  std::condition_variable cv_;
  bool opening_ = false;
  bool aborted_ = false;
};

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(NextItem, CanContinueGaplesslyChecksCompatibility) {
  const MediaInfo current = MakeMediaInfo(true, VideoCodec::kH264, 1280, 720,
                                          AudioCodec::kAAC, 48000);
  const MediaInfo match = MakeMediaInfo(true, VideoCodec::kH264, 1280, 720,
                                        AudioCodec::kAAC, 48000);
  std::string why;
  EXPECT_TRUE(CanContinueGaplessly(current, 0, 1, match, 0, &why));

  const MediaInfo unseekable = MakeMediaInfo(false, VideoCodec::kH264, 1280,
                                             720, AudioCodec::kAAC, 48000);
  EXPECT_TRUE(!CanContinueGaplessly(current, 0, 1, unseekable, 0, &why));
  EXPECT_EQ(why, "it cannot seek");

  const MediaInfo audio_only =
      MakeMediaInfo(true, VideoCodec::kUnknown, 0, 0, AudioCodec::kAAC, 48000);
  EXPECT_TRUE(!CanContinueGaplessly(current, 0, 1, audio_only, -1, &why));
  EXPECT_EQ(why, "other kinds of tracks");

  const MediaInfo diff_res = MakeMediaInfo(true, VideoCodec::kH264, 1920, 1080,
                                           AudioCodec::kAAC, 48000);
  EXPECT_TRUE(!CanContinueGaplessly(current, 0, 1, diff_res, 0, &why));
  EXPECT_EQ(why, "another video format");

  const MediaInfo diff_audio = MakeMediaInfo(true, VideoCodec::kH264, 1280, 720,
                                             AudioCodec::kAAC, 44100);
  EXPECT_TRUE(!CanContinueGaplessly(current, 0, 1, diff_audio, 0, &why));
  EXPECT_EQ(why, "another audio format");
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(NextItemLoader, JoinsRewindsAndDropsInvalidatedItems) {
  std::mutex ready_mutex;
  std::condition_variable ready_cv;
  int ready_count = 0;

  NextItemLoader loader([&] {
    std::lock_guard<std::mutex> lock(ready_mutex);
    ready_count++;
    ready_cv.notify_all();
  });

  EXPECT_TRUE(loader.status() == NextItemLoader::Status::kNone);

  const MediaInfo current = MakeMediaInfo(true, VideoCodec::kH264, 1280, 720,
                                          AudioCodec::kAAC, 48000);
  MediaInfo next_info = MakeMediaInfo(true, VideoCodec::kH264, 1280, 720,
                                      AudioCodec::kAAC, 48000);
  next_info.start_time = 500;
  auto demuxer = std::make_unique<FakeDemuxer>(next_info, /*ok=*/true);
  FakeDemuxer* raw_demuxer = demuxer.get();
  loader.Set("mem://next.mp4", std::move(demuxer), /*max_bitrate=*/2000000);
  EXPECT_EQ(raw_demuxer->last_max_bandwidth.load(), 2000000);

  {
    std::unique_lock<std::mutex> lock(ready_mutex);
    ready_cv.wait(lock, [&] { return ready_count >= 1; });
  }
  EXPECT_TRUE(loader.status() == NextItemLoader::Status::kDone);

  std::unique_ptr<NextItem> taken;
  int next_video = -1;
  int next_audio = -1;
  const auto check = loader.TryTakeForJoin(
      current, 0, 1,
      [](const MediaInfo& info, const std::vector<VariantInfo>& /*variants*/) {
        return info.default_video_stream;
      },
      &taken, &next_video, &next_audio);
  EXPECT_TRUE(check == NextItemLoader::JoinCheck::kReady);
  EXPECT_TRUE(taken != nullptr);
  EXPECT_EQ(next_video, 0);
  EXPECT_EQ(next_audio, 1);
  EXPECT_TRUE(loader.status() == NextItemLoader::Status::kNone);

  // Join the open thread before rewinding and restoring.
  if (taken->thread.joinable()) {
    taken->thread.join();
  }
  loader.RewindAndRestore(std::move(taken));
  EXPECT_EQ(raw_demuxer->seek_count.load(), 1);
  EXPECT_EQ(raw_demuxer->last_seek.load(), 500);
  EXPECT_TRUE(loader.status() == NextItemLoader::Status::kDone);

  // Clear() invalidates an item taken earlier so RewindAndRestore() drops it.
  auto done_item = loader.TakeIfDone();
  EXPECT_TRUE(done_item != nullptr);
  loader.Clear();
  loader.RewindAndRestore(std::move(done_item));
  EXPECT_TRUE(loader.status() == NextItemLoader::Status::kNone);
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(NextItemLoader, ClearAbortsAndJoinsInFlightOpen) {
  NextItemLoader loader;
  auto blocking = std::make_unique<FakeDemuxer>(MediaInfo(), false, true);
  FakeDemuxer* raw = blocking.get();
  loader.Set("mem://slow.mp4", std::move(blocking), 0);
  raw->WaitUntilOpening();
  EXPECT_TRUE(loader.status() == NextItemLoader::Status::kOpening);
  loader.Clear();
  EXPECT_TRUE(loader.status() == NextItemLoader::Status::kNone);
}

}  // namespace
}  // namespace lychee
