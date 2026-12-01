#define LOG_TAG "player"

#include "pipeline/player/next_item.h"

#include "base/log.h"
#include "base/thread_name.h"

namespace lychee {

bool CanContinueGaplessly(const MediaInfo& current,
                          int video_stream,
                          int audio_stream,
                          const MediaInfo& next,
                          int next_video,
                          std::string* why) {
  // Seeks before it starts take it back, to read it from its start again.
  if (!next.seekable) {
    *why = "it cannot seek";
    return false;
  }
  const bool video = video_stream >= 0;
  const bool audio = audio_stream >= 0;
  const bool next_audio = next.default_audio_stream >= 0;
  if (video != (next_video >= 0) || audio != next_audio) {
    *why = "other kinds of tracks";
    return false;
  }
  // The decoders go on after a drain and a flush, as at a loop's boundary,
  // so the next item must need no other configuration.
  if (video) {
    const VideoConfig& a = current.streams[video_stream].video;
    const VideoConfig& b = next.streams[next_video].video;
    if (a.codec == VideoCodec::kUnknown || a.codec != b.codec ||
        a.codec_name != b.codec_name || a.width != b.width ||
        a.height != b.height || a.rotation != b.rotation ||
        a.sar_num != b.sar_num || a.sar_den != b.sar_den ||
        a.color != b.color || a.frame_rate != b.frame_rate ||
        a.low_delay != b.low_delay || a.extradata != b.extradata ||
        !CodecPrivateMatches(a.codec_private, b.codec_private)) {
      *why = "another video format";
      return false;
    }
  }
  if (audio) {
    const AudioConfig& a = current.streams[audio_stream].audio;
    const AudioConfig& b = next.streams[next.default_audio_stream].audio;
    if (a.codec == AudioCodec::kUnknown || a.codec != b.codec ||
        a.codec_name != b.codec_name || a.sample_rate != b.sample_rate ||
        a.channels != b.channels || a.extradata != b.extradata ||
        !CodecPrivateMatches(a.codec_private, b.codec_private)) {
      *why = "another audio format";
      return false;
    }
  }
  return true;
}

NextItemLoader::NextItemLoader(std::function<void()> on_ready)
    : on_ready_(std::move(on_ready)) {}

NextItemLoader::~NextItemLoader() {
  Clear();
}

void NextItemLoader::Set(const std::string& url,
                         std::unique_ptr<Demuxer> demuxer,
                         int64_t max_bitrate) {
  Clear();
  if (!demuxer) {
    return;
  }
  auto item = std::make_unique<NextItem>();
  item->url = url;
  item->demuxer = std::move(demuxer);
  std::unique_ptr<NextItem> replaced;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    replaced = std::move(next_);
    // An HLS master playlist starts within the cap, as at an open.
    item->demuxer->SetVariantPolicy(-1, max_bitrate);
    item->serial = ++serial_;
    NextItem* next = item.get();
    // Started under the lock, so that whoever takes |next_| joins it.
    next->thread = std::thread([this, next] {
      SetCurrentThreadName("lychee-next");
      std::string error;
      const bool ok = next->demuxer->Open(next->url, &error);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        next->done = true;
        next->ok = ok;
        next->error = std::move(error);
      }
      if (on_ready_) {
        on_ready_();
      }
    });
    next_ = std::move(item);
    LOGI("opening the next item %s", url.c_str());
  }
  Drop(std::move(replaced));
}

std::unique_ptr<NextItem> NextItemLoader::TakeAndInvalidate() {
  std::lock_guard<std::mutex> lock(mutex_);
  ++serial_;
  return std::move(next_);
}

void NextItemLoader::Clear() {
  Drop(TakeAndInvalidate());
}

NextItemLoader::Status NextItemLoader::status() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!next_) {
    return Status::kNone;
  }
  return next_->done ? Status::kDone : Status::kOpening;
}

void NextItemLoader::SetMaxBitrate(int64_t bitrate) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (next_ && next_->demuxer) {
    next_->demuxer->SetVariantPolicy(-1, bitrate);
  }
}

NextItemLoader::JoinCheck NextItemLoader::TryTakeForJoin(
    const MediaInfo& current,
    int video_stream,
    int audio_stream,
    const VideoPicker& pick_video,
    std::unique_ptr<NextItem>* out,
    int* next_video,
    int* next_audio) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!next_) {
    return JoinCheck::kNone;
  }
  if (!next_->done) {
    return JoinCheck::kOpening;
  }
  if (!next_->ok) {
    return JoinCheck::kFailed;
  }
  const MediaInfo& info = next_->demuxer->media_info();
  const int video = pick_video(info, next_->demuxer->variants());
  const int audio = info.default_audio_stream;
  std::string why;
  if (!CanContinueGaplessly(current, video_stream, audio_stream, info, video,
                            &why)) {
    LOGI("the next item %s switches at the end: %s", next_->url.c_str(),
         why.c_str());
    return JoinCheck::kIncompatible;
  }
  *next_video = video;
  *next_audio = audio;
  *out = std::move(next_);
  return JoinCheck::kReady;
}

std::unique_ptr<NextItem> NextItemLoader::TakeIfDone() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!next_ || !next_->done) {
    return nullptr;
  }
  return std::move(next_);
}

void NextItemLoader::RewindAndRestore(std::unique_ptr<NextItem> item) {
  if (!item) {
    return;
  }
  // Read from its start again, and out of a Seek()'s interrupt.
  if (!item->demuxer->Seek(item->demuxer->media_info().start_time)) {
    LOGW("the next item %s cannot go back to its start: dropped",
         item->url.c_str());
    return;
  }
  std::unique_ptr<NextItem> discarded;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // Unless Set() or Clear() came since.
    if (!next_ && item->serial == serial_) {
      LOGI("the next item %s joins at the end again", item->url.c_str());
      next_ = std::move(item);
    } else {
      discarded = std::move(item);
    }
  }
  // |discarded| is destroyed unlocked.
}

void NextItemLoader::Drop(std::unique_ptr<NextItem> item) {
  if (!item) {
    return;
  }
  // Ends an open in progress.
  item->demuxer->Abort();
  if (item->thread.joinable()) {
    item->thread.join();
  }
}

}  // namespace lychee
