#define LOG_TAG "player"

#include "pipeline/player/external_subtitles.h"

#include <utility>

#include "backends/builtin/subtitle_file.h"
#include "base/log.h"
#include "base/thread_name.h"
#include "media/factory.h"

namespace lychee {

namespace {

std::unique_ptr<DataSource> DefaultOpenInput(const std::string& url,
                                             std::string* error,
                                             const std::string& headers) {
  return OpenInput(url, error, headers);
}

}  // namespace

ExternalSubtitleManager::ExternalSubtitleManager()
    : ExternalSubtitleManager(DefaultOpenInput) {}

ExternalSubtitleManager::ExternalSubtitleManager(InputOpener opener)
    : opener_(opener ? std::move(opener) : InputOpener(DefaultOpenInput)) {}

ExternalSubtitleManager::~ExternalSubtitleManager() {
  CancelAndJoin();
}

int ExternalSubtitleManager::StartLoad(LoadRequest request,
                                       CompletionCallback on_complete) {
  if (request.url.empty()) {
    return -1;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (stopping_) {
    return -1;
  }
  const int stream_id = next_stream_id_++;
  pending_loads_++;
  load_threads_.emplace_back(&ExternalSubtitleManager::LoadWorker, this,
                             stream_id, std::move(request),
                             std::move(on_complete));
  return stream_id;
}

ExternalSubtitleManager::CommitStatus ExternalSubtitleManager::CommitLoad(
    LoadResult result,
    bool cancelled) {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_loads_--;
  if (cancelled || stopping_) {
    return CommitStatus::kCancelled;
  }
  if (!result.error_.empty()) {
    LOGW("subtitle %s not added: %s", result.url_.c_str(),
         result.error_.c_str());
    return CommitStatus::kFailed;
  }
  LOGI("subtitle %s added: %s, %zu cues, stream %d", result.url_.c_str(),
       result.track_.codec.c_str(), result.cue_count_, result.stream_id_);
  tracks_[result.stream_id_] = std::move(result.track_);
  return CommitStatus::kAdded;
}

void ExternalSubtitleManager::InterruptLoads() {
  std::lock_guard<std::mutex> lock(mutex_);
  stopping_ = true;
  for (DataSource* source : active_sources_) {
    source->Interrupt();
  }
}

void ExternalSubtitleManager::JoinLoads() {
  std::vector<std::thread> loads;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    loads.swap(load_threads_);
  }
  for (std::thread& load : loads) {
    if (load.joinable()) {
      load.join();
    }
  }
  std::lock_guard<std::mutex> lock(mutex_);
  stopping_ = false;
}

void ExternalSubtitleManager::CancelAndJoin() {
  InterruptLoads();
  JoinLoads();
}

ExternalSubtitleManager::SavedTracks ExternalSubtitleManager::TakeTracks() {
  SavedTracks saved;
  std::lock_guard<std::mutex> lock(mutex_);
  saved.tracks_ = std::move(tracks_);
  tracks_.clear();
  return saved;
}

void ExternalSubtitleManager::RestoreTracks(SavedTracks saved) {
  std::lock_guard<std::mutex> lock(mutex_);
  tracks_ = std::move(saved.tracks_);
}

void ExternalSubtitleManager::ClearTracks() {
  std::lock_guard<std::mutex> lock(mutex_);
  tracks_.clear();
}

bool ExternalSubtitleManager::HasPendingLoads() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return pending_loads_ > 0;
}

bool ExternalSubtitleManager::Contains(int stream_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return tracks_.count(stream_id) != 0;
}

void ExternalSubtitleManager::AppendStreamIds(std::vector<int>* out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& [stream_id, track] : tracks_) {
    out->push_back(stream_id);
  }
}

bool ExternalSubtitleManager::GetTrackInfo(int stream_id,
                                           ExternalSubtitleInfo* info) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = tracks_.find(stream_id);
  if (it == tracks_.end()) {
    return false;
  }
  info->stream_id = stream_id;
  info->codec = it->second.codec;
  info->language = it->second.language;
  info->title = it->second.title;
  return true;
}

std::string ExternalSubtitleManager::TextAt(int stream_id, int64_t time) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = tracks_.find(stream_id);
  if (it == tracks_.end() || !it->second.renderer) {
    return std::string();
  }
  return it->second.renderer->TextAt(time);
}

std::shared_ptr<const SubtitleImages> ExternalSubtitleManager::ImagesAt(
    int stream_id,
    int64_t time,
    int width,
    int height,
    int video_width,
    int video_height) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = tracks_.find(stream_id);
  if (it == tracks_.end() || !it->second.renderer) {
    return nullptr;
  }
  return it->second.renderer->ImagesAt(time, width, height, video_width,
                                       video_height);
}

uint64_t ExternalSubtitleManager::ImagesKeyAt(int stream_id,
                                              int64_t time) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = tracks_.find(stream_id);
  if (it == tracks_.end() || !it->second.renderer) {
    return 0;
  }
  return it->second.renderer->ImagesKeyAt(time);
}

void ExternalSubtitleManager::LoadWorker(
    int stream_id,
    LoadRequest request,
    const CompletionCallback& on_complete) {
  SetCurrentThreadName("lychee-subtitle");
  std::string error;
  std::string data;
  std::unique_ptr<DataSource> source =
      opener_(request.url, &error, request.headers);
  bool stopped = false;
  if (source) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopped = stopping_;
      if (!stopped) {
        active_sources_.insert(source.get());
      }
    }
    // The whole file: subtitles are small, and once in memory a seek
    // needs nothing more.
    uint8_t buffer[64 * 1024];
    while (!stopped) {
      const int64_t read = source->Read(static_cast<int64_t>(data.size()),
                                        buffer, sizeof(buffer));
      if (read < 0) {
        error = source->error();
        break;
      }
      if (read == 0) {
        break;
      }
      data.append(reinterpret_cast<const char*>(buffer),
                  static_cast<size_t>(read));
      if (data.size() > kMaxFileBytes) {
        error = "larger than " + std::to_string(kMaxFileBytes >> 20) + " MB";
        break;
      }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    active_sources_.erase(source.get());
    stopped = stopped || stopping_;
  }
  std::vector<SubtitleCue> cues;
  std::string format;
  if (error.empty() && !stopped &&
      !ParseSubtitleFile(data, request.encoding, &cues, &format)) {
    error = "not a SubRip, WebVTT or ASS file with cues";
  }
  LoadResult result;
  result.stream_id_ = stream_id;
  result.select_ = request.select;
  result.url_ = std::move(request.url);
  result.error_ = std::move(error);
  if (result.error_.empty() && !stopped) {
    result.cue_count_ = cues.size();
    result.track_.renderer = std::make_unique<SubtitleRenderer>();
    for (SubtitleCue& cue : cues) {
      result.track_.renderer->AddCue(std::move(cue));
    }
    result.track_.codec = std::move(format);
    result.track_.language = std::move(request.language);
    result.track_.title = std::move(request.title);
  }
  if (on_complete) {
    on_complete(std::move(result));
  } else {
    CommitLoad(std::move(result), /*cancelled=*/false);
  }
}

}  // namespace lychee
