#define LOG_TAG "audio_renderer"

#include "pipeline/audio/audio_renderer.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <thread>

#include "base/log.h"
#include "base/thread_name.h"
#include "base/time.h"
#include "media/factory.h"

namespace lychee {

namespace {

// Decode ahead at most this much.
constexpr int64_t kMaxBufferedDuration = kMicrosPerSecond;
// Enough to start playing.
constexpr int64_t kPrerollDuration = 200 * kMicrosPerMilli;
// Live: a sample this late is still played, so a device clock running a
// little slow does not cut every buffer.
constexpr int64_t kLiveLateTolerance = 2 * kMicrosPerMilli;
// A device that pulls nothing for this long while playing is given up on.
// Bluetooth headphones take ~300 ms to start.
constexpr int64_t kDeviceTimeout = 2 * kMicrosPerSecond;
// Audio pulled for a stalled device reaches this far past now, as a
// device's buffer does, so the clock does not stop between pulls.
constexpr int64_t kStalledDeviceLead = 50 * kMicrosPerMilli;
// A seek or pause fades out the audio playing, and the audio after it in,
// over this long: short enough not to be heard as a fade, long enough not
// to click.
constexpr int64_t kFadeDuration = 10 * kMicrosPerMilli;
// Decoded audio whose timestamp is off by at most this much from where the
// audio before it ended continues it: the container rounded the timestamp
// (Matroska keeps milliseconds, and Opus's first block starts 0.5 ms off
// one). Cut by its own timestamp at a loop's end, each pass would lose
// that much and the next start that far off in phase.
constexpr int64_t kTimestampJitter = 2 * kMicrosPerMilli;
// A paused device that has not taken the fade-out by then is stopped
// without it.
constexpr int64_t kFadeOutTimeout = 500 * kMicrosPerMilli;
// How long a stop waits for the device to play its fade-out: the fade,
// and the device's latency up to a point.
constexpr auto kStopFadeTimeout = std::chrono::milliseconds(100);

// A sink that failed to start is started again this often while
// playing; the stalled device's audio is pulled for meanwhile.
constexpr int64_t kSinkStartRetry = 1 * kMicrosPerSecond;

// GetPlayedSamples() keeps this much of what the device played (a device's
// latency, up to ~300 ms on Bluetooth, and a window to analyse), and
// records for this long after its last call.
constexpr int64_t kTapDuration = 2 * kMicrosPerSecond;
constexpr int64_t kTapLinger = 1 * kMicrosPerSecond;

std::atomic<bool> g_devices_stalled{false};
std::atomic<int> g_failed_sink_starts{0};

}  // namespace

AudioRenderer::AudioRenderer(MediaClock* clock, Live* live)
    : clock_(clock), live_(live) {}

AudioRenderer::~AudioRenderer() {
  Stop();
  sink_.reset();
}

bool AudioRenderer::Initialize(const AudioConfig& config,
                               PacketQueue* queue,
                               std::string* error) {
  queue_ = queue;
  sink_ = CreateAudioSink();
  if (!sink_) {
    *error = "no audio sink in this build";
    return false;
  }
  if (!sink_->Open(
          [this](float* destination, int frames, int64_t playout_time) {
            if (g_devices_stalled.load(std::memory_order_relaxed)) {
              return 0;
            }
            return Render(destination, frames, playout_time, true);
          },
          error)) {
    return false;
  }
  format_ = sink_->format();
  algorithm_.Initialize(format_.channels, format_.sample_rate);
  // Room for any device period (CoreAudio's at most 4096 frames, AAudio's
  // and WASAPI's 10 to 40 ms) and for PullForStalledDevice()'s pulls, so
  // the real-time thread does not allocate; Render() grows it past that.
  render_bus_ =
      AudioBus(format_.channels, std::max(4096, format_.sample_rate / 10));
  fade_out_ = AudioBus(format_.channels, FadeFrames());
  for (auto& decoder : CreateAudioDecoders()) {
    std::string decoder_error;
    if (decoder->Initialize(config, format_, &decoder_error)) {
      decoder_ = std::move(decoder);
      return true;
    }
    LOGI("%s decoder rejected %s: %s", decoder->name(),
         config.codec_name.c_str(), decoder_error.c_str());
    *error = decoder_error;
  }
  if (error->empty()) {
    *error = "no audio decoder in this build";
  }
  return false;
}

void AudioRenderer::Start(int64_t start_time) {
  start_time_ = start_time;
  thread_ = std::thread(&AudioRenderer::DecodeLoop, this);
}

void AudioRenderer::StopDecoding() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = true;
  }
  condition_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
}

void AudioRenderer::Retire() {
  SetPlaying(false);
  // Stops the sink now if it has no fade-out to play.
  UpdateSink(NowMicros());
  StopDecoding();
}

bool AudioRenderer::SinkStopped() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !sink_running_ && !sink_started_;
}

void AudioRenderer::FadeOutForStop() {
  SetPlaying(false);
  const auto give_up = std::chrono::steady_clock::now() + kStopFadeTimeout;
  for (;;) {
    UpdateSink(NowMicros());
    std::unique_lock<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    if ((!sink_running_ && !sink_started_) || now >= give_up) {
      return;
    }
    // Render() notifies after each pull, and sets when the device will
    // have played the fade-out once it has taken it all.
    auto until = give_up;
    if (stop_sink_at_ != kNoTimestamp) {
      until = std::min(until, now + std::chrono::microseconds(std::max<int64_t>(
                                        stop_sink_at_ - NowMicros(), 0)));
    }
    condition_.wait_until(lock, until);
  }
}

void AudioRenderer::Stop() {
  StopDecoding();
  if (sink_) {
    sink_->Stop();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  sink_started_ = false;
}

void AudioRenderer::DecodeLoop() {
  SetCurrentThreadName("lychee-adecode");
  uint64_t decoder_generation = 0;
  // Where the decoded audio so far ends: |anchor_pts| plus
  // |anchor_frames| (Chromium's AudioDiscardHelper likewise counts frames
  // from the first timestamp on). Counted in frames, since a buffer's
  // duration in microseconds is rounded.
  int64_t anchor_pts = kNoTimestamp;
  int64_t anchor_frames = 0;
  PacketQueue::Entry entry;
  while (queue_->Pop(&entry)) {
    if (entry.generation != decoder_generation) {
      decoder_->Flush();
      decoder_generation = entry.generation;
      anchor_pts = kNoTimestamp;
    }
    uint64_t generation = entry.generation;
    auto output = [this, generation, &anchor_pts,
                   &anchor_frames](std::shared_ptr<AudioBuffer> buffer) {
      if (buffer->pts != kNoTimestamp) {
        const int64_t next_pts = anchor_pts == kNoTimestamp
                                     ? kNoTimestamp
                                     : anchor_pts + anchor_frames *
                                                        kMicrosPerSecond /
                                                        buffer->sample_rate;
        if (next_pts != kNoTimestamp &&
            std::abs(buffer->pts - next_pts) <= kTimestampJitter) {
          buffer->pts = next_pts;
        } else {
          anchor_pts = buffer->pts;
          anchor_frames = 0;
        }
        anchor_frames += buffer->frames();
      }
      OnBuffer(std::move(buffer), generation);
    };
    if (entry.packet->boundary) {
      // A loop: play this pass up to the boundary and the next from there,
      // as if seeking to it.
      decoder_->Decode(*EncodedPacket::CreateEndOfStream(-1), output);
      decoder_->Restart();
      anchor_pts = kNoTimestamp;
      std::lock_guard<std::mutex> lock(mutex_);
      if (generation == generation_) {
        algorithm_.EndInputAt(entry.packet->pts);
        start_time_ = entry.packet->pts;
      }
      continue;
    }
    bool ok = decoder_->Decode(*entry.packet, output);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ok) {
      LOGE("%s decoder failed", decoder_->name());
      failed_ = true;
      break;
    }
    if (entry.packet->end_of_stream && generation == generation_) {
      end_of_stream_ = true;
    }
    if (stopped_) {
      break;
    }
  }
}

void AudioRenderer::OnBuffer(std::shared_ptr<AudioBuffer> buffer,
                             uint64_t generation) {
  // For the boost's limit, outside the lock the device's thread takes.
  float peak = 0;
  for (float sample : buffer->samples) {
    peak = std::max(peak, std::abs(sample));
  }
  std::unique_lock<std::mutex> lock(mutex_);
  waiting_ = true;
  condition_.wait(lock, [&] {
    return stopped_ || generation != generation_ ||
           BufferedDurationLocked() < kMaxBufferedDuration;
  });
  waiting_ = false;
  if (stopped_ || generation != generation_) {
    return;
  }
  gain_.NotePeak(peak, RampFramesLocked());
  if (live_) {
    live_frames_ += buffer->frames();
    live_buffers_.push_back(std::move(buffer));
    return;
  }
  // Accurate seek: drop audio before the seek target.
  if (start_time_ != kNoTimestamp && buffer->pts != kNoTimestamp) {
    int64_t end = buffer->pts + buffer->duration();
    if (end <= start_time_) {
      return;
    }
    if (buffer->pts < start_time_) {
      // Rounded as EndInputAt() rounds the end of a pass, or a loop's
      // passes would differ by a frame.
      int skip = static_cast<int>(
          std::llround(static_cast<double>(start_time_ - buffer->pts) *
                       buffer->sample_rate / kMicrosPerSecond));
      skip = std::min(skip, buffer->frames());
      buffer->samples.erase(
          buffer->samples.begin(),
          buffer->samples.begin() +
              static_cast<ptrdiff_t>(skip) * buffer->channels);
      buffer->pts +=
          static_cast<int64_t>(skip) * kMicrosPerSecond / buffer->sample_rate;
    }
  }
  algorithm_.EnqueueBuffer(std::move(buffer));
}

int AudioRenderer::Render(float* destination,
                          int frames,
                          int64_t playout_time,
                          bool from_device) {
  int written = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // Under the lock: SetRate() fades out at the rate before it.
    const double rate = rate_;
    const int64_t first_playout_time = playout_time;
    if (from_device) {
      device_pull_time_ = NowMicros();
      output_latency_.store(playout_time - device_pull_time_,
                            std::memory_order_relaxed);
      if (stalled_playout_time_ != kNoTimestamp) {
        LOGI("audio device pulls again");
        stalled_playout_time_ = kNoTimestamp;
      }
    } else if (stalled_playout_time_ == kNoTimestamp) {
      // The device took over meanwhile.
      return 0;
    }
    if (render_bus_.frames() < frames) {
      render_bus_.Resize(frames);
    }
    // First what is left of the fade-out of the audio a seek or pause cut.
    const int faded = std::min(frames, fade_out_frames_ - fade_out_offset_);
    if (faded > 0) {
      fade_out_.CopyPartialFramesTo(fade_out_offset_, faded, 0, &render_bus_);
      fade_out_offset_ += faded;
      playout_time +=
          static_cast<int64_t>(faded) * kMicrosPerSecond / format_.sample_rate;
      if (playing_ && fade_out_end_pts_ != kNoTimestamp) {
        // A rate-change fade is still audio at the previous rate.
        const double micros_per_frame =
            fade_out_rate_ * kMicrosPerSecond / format_.sample_rate;
        const int64_t end_pts =
            fade_out_end_pts_ -
            static_cast<int64_t>((fade_out_frames_ - fade_out_offset_) *
                                 micros_per_frame);
        clock_->UpdateFromAudio(
            end_pts - static_cast<int64_t>(faded * micros_per_frame),
            first_playout_time, end_pts, fade_out_rate_);
      }
      if (fade_out_offset_ == fade_out_frames_ && !playing_) {
        stop_sink_at_ = playout_time;
      }
    }
    // Then the audio playing, if any.
    const int requested = playing_ ? frames - faded : 0;
    int filled = 0;
    if (requested > 0 && live_) {
      live_->output_lead.store(playout_time - NowMicros(),
                               std::memory_order_relaxed);
      filled = RenderLiveLocked(requested, playout_time);
    } else if (requested > 0) {
      filled = algorithm_.FillBuffer(
          &render_bus_, faded, std::min(requested, FramesBeforeEndLocked(rate)),
          rate);
      const int fade_frames = FadeFrames();
      for (int k = 0; k < format_.channels && fade_in_frames_ < fade_frames;
           ++k) {
        float* samples = render_bus_.channel(k) + faded;
        for (int i = 0; i < filled && fade_in_frames_ + i < fade_frames; ++i) {
          samples[i] *= static_cast<float>(fade_in_frames_ + i + 1) /
                        static_cast<float>(fade_frames);
        }
      }
      fade_in_frames_ = std::min(fade_frames, fade_in_frames_ + filled);
    }
    written = faded + filled;
    if (from_device && written > 0) {
      device_playout_end_ = std::max(
          device_playout_end_,
          first_playout_time + static_cast<int64_t>(written) *
                                   kMicrosPerSecond / format_.sample_rate);
    }
    if (requested == 0) {
      // Paused, or the fade-out filled the buffer: nothing for the clock.
    } else if (filled == 0 && end_of_stream_) {
      // WSOLA keeps less than a window it cannot use: drop it so the stream
      // can end.
      algorithm_.FlushBuffers();
    } else if (const int64_t end_pts = algorithm_.NextOutputTimestamp();
               filled > 0 && end_pts != kNoTimestamp && !live_) {
      // Under the lock: a device taking over from PullForStalledDevice()
      // must not have its update overwritten by an older one.
      // |filled| frames at |rate| cover this much media time.
      const int64_t span = static_cast<int64_t>(
          filled * rate * kMicrosPerSecond / format_.sample_rate);
      clock_->UpdateFromAudio(end_pts - span, playout_time, end_pts, rate);
    }
    UpdateDrainedClockLocked();
    // PullForStalledDevice() drops what it pulls.
    if (destination) {
      const int channels = format_.channels;
      for (int i = 0; i < written; ++i) {
        const float level = gain_.Next();
        for (int k = 0; k < channels; ++k) {
          float sample = render_bus_.channel(k)[i] * level;
          // A boost whose peak limit came late (the decoder barely keeps
          // up), or WSOLA overshooting it: clip rather than wrap.
          if (level > 1.0f) {
            sample = std::clamp(sample, -1.0f, 1.0f);
          }
          destination[i * channels + k] = sample;
        }
      }
      if (tap_.initialized() && device_pull_time_ < tap_until_) {
        tap_.Write(destination, channels, written, frames, first_playout_time);
      }
    } else {
      gain_.Skip(written);
    }
  }
  condition_.notify_all();
  return written;
}

int AudioRenderer::RenderLiveLocked(int frames, int64_t playout_time) {
  const int rate = format_.sample_rate;
  const int channels = format_.channels;
  int written = 0;
  int64_t late = 0;
  int64_t silence = 0;
  while (written < frames && !live_buffers_.empty()) {
    const AudioBuffer& buffer = *live_buffers_.front();
    const int available = buffer.frames() - live_offset_;
    if (available <= 0 || buffer.pts == kNoTimestamp) {
      live_frames_ -= available;
      live_buffers_.pop_front();
      live_offset_ = 0;
      continue;
    }
    const int64_t due =
        playout_time + static_cast<int64_t>(written) * kMicrosPerSecond / rate;
    const int64_t pts = buffer.pts + static_cast<int64_t>(live_offset_) *
                                         kMicrosPerSecond / rate;
    // Frames from |from| to |to|, at most |limit|, computed in 64 bits
    // first: a timestamp far off would overflow the product or the int.
    auto frames_between = [rate](int64_t from, int64_t to, int limit) {
      const int64_t micros = std::min<int64_t>(
          to - from, static_cast<int64_t>(limit) * kMicrosPerSecond / rate + 1);
      return static_cast<int>(
          std::min<int64_t>(micros * rate / kMicrosPerSecond, limit));
    };
    if (pts < due - kLiveLateTolerance) {
      // Too late to be heard in time.
      const int skip = std::max(frames_between(pts, due, available), 1);
      live_offset_ += skip;
      live_frames_ -= skip;
      late += skip;
      continue;
    }
    int count;
    if (pts - due > kMicrosPerSecond / rate) {
      // Not due yet: silence until it is.
      count = frames_between(due, pts, frames - written);
      for (int k = 0; k < channels; ++k) {
        std::fill_n(render_bus_.channel(k) + written, count, 0.0f);
      }
      if (live_started_) {
        silence += count;
      }
    } else {
      count = std::min(frames - written, available);
      const float* source =
          buffer.samples.data() + static_cast<size_t>(live_offset_) * channels;
      for (int k = 0; k < channels; ++k) {
        float* destination = render_bus_.channel(k) + written;
        for (int i = 0; i < count; ++i) {
          destination[i] = source[i * channels + k];
        }
      }
      live_offset_ += count;
      live_frames_ -= count;
      live_started_ = true;
    }
    written += count;
  }
  // The queue ran empty: the device pads the rest with silence.
  if (live_started_) {
    silence += frames - written;
  }
  if (late > 0) {
    live_->late.fetch_add(late * kMicrosPerSecond / rate,
                          std::memory_order_relaxed);
  }
  if (silence > 0) {
    live_->silence.fetch_add(silence * kMicrosPerSecond / rate,
                             std::memory_order_relaxed);
  }
  return written;
}

void AudioRenderer::Flush(uint64_t generation, int64_t start_time) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (playing_) {
      FadeOutLocked();
    }
    fade_in_frames_ = 0;
    generation_ = generation;
    start_time_ = start_time;
    algorithm_.FlushBuffers();
    fade_out_end_pts_ = kNoTimestamp;
    live_buffers_.clear();
    live_offset_ = 0;
    live_frames_ = 0;
    live_started_ = false;
    end_time_ = kNoTimestamp;
    end_of_stream_ = false;
    device_playout_end_ = kNoTimestamp;
  }
  condition_.notify_all();
}

void AudioRenderer::SetPlaying(bool playing) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (playing_ == playing) {
    return;
  }
  playing_ = playing;
  const int64_t now = NowMicros();
  if (playing) {
    // The device gets kDeviceTimeout from here, or a stalled one is
    // pulled for from here on.
    device_pull_time_ = now;
    if (stalled_playout_time_ != kNoTimestamp) {
      stalled_playout_time_ = now;
    }
    fade_in_frames_ = 0;
    stop_sink_at_ = kNoTimestamp;
    sink_running_ = true;
  } else {
    FadeOutLocked();
    fade_out_end_pts_ = kNoTimestamp;
    const bool has_device = sink_started_ && !sink_start_failed_;
    if (has_device && fade_out_offset_ < fade_out_frames_) {
      // The device plays the fade-out; UpdateSink() stops it then.
      stop_sink_at_ = now + kFadeOutTimeout;
    } else if (has_device && InputDrainedLocked() &&
               device_playout_end_ > now) {
      // The tail already queued to the device plays out like a fade.
      stop_sink_at_ = device_playout_end_;
    } else {
      sink_running_ = false;
    }
  }
}

void AudioRenderer::UpdateSink(int64_t now) {
  bool start = false;
  bool stop = false;
  bool retry = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // The decoder may report EOS after the last device callback.
    UpdateDrainedClockLocked();
    // Paused, and the device has played the fade-out, or never took it.
    if (!playing_ && sink_running_ && stop_sink_at_ != kNoTimestamp &&
        now >= stop_sink_at_) {
      sink_running_ = false;
      stop_sink_at_ = kNoTimestamp;
      fade_out_offset_ = fade_out_frames_;
    }
    if (sink_running_) {
      start =
          !sink_started_ || (sink_start_failed_ && now >= sink_start_retry_at_);
    } else {
      stop = sink_started_;
    }
    retry = sink_start_failed_;
  }
  // One thread at a time calls this, so nothing changed the sink's state
  // meanwhile.
  if (start) {
    const bool started = StartSink();
    std::lock_guard<std::mutex> lock(mutex_);
    sink_started_ = true;
    sink_start_failed_ = !started;
    if (!started) {
      sink_start_retry_at_ = now + kSinkStartRetry;
    } else if (retry) {
      LOGI("audio device started on retry");
    }
  } else if (stop) {
    sink_->Stop();
    std::lock_guard<std::mutex> lock(mutex_);
    device_playout_end_ = kNoTimestamp;
    sink_started_ = false;
    sink_start_failed_ = false;
  }
}

int AudioRenderer::RampFramesLocked() const {
  // Before playing (a new renderer takes the player's settings) nothing
  // plays to ramp from, and playing starts with a fade-in.
  return playing_ ? FadeFrames() : 0;
}

int AudioRenderer::FadeFrames() const {
  return static_cast<int>(kFadeDuration * format_.sample_rate /
                          kMicrosPerSecond);
}

void AudioRenderer::FadeOutLocked(bool for_rate_change) {
  // Live input plays each sample when it is due; one already fading out
  // goes on.
  if (live_ || fade_out_offset_ < fade_out_frames_) {
    return;
  }
  const int frames = FadeFrames();
  if (fade_out_.frames() < frames) {
    fade_out_ = AudioBus(format_.channels, frames);
  }
  const double rate = rate_;
  fade_out_frames_ = algorithm_.FillBuffer(
      &fade_out_, 0, std::min(frames, FramesBeforeEndLocked(rate)), rate);
  fade_out_offset_ = 0;
  fade_out_end_pts_ =
      for_rate_change ? algorithm_.NextOutputTimestamp() : kNoTimestamp;
  fade_out_rate_ = rate;
  // From where a fade-in still under way has got to, down to silence.
  for (int k = 0; k < format_.channels; ++k) {
    float* samples = fade_out_.channel(k);
    for (int i = 0; i < fade_out_frames_; ++i) {
      const float in =
          std::min(1.0f, static_cast<float>(fade_in_frames_ + i + 1) /
                             static_cast<float>(frames));
      const float out = 1.0f - static_cast<float>(i + 1) /
                                   static_cast<float>(fade_out_frames_);
      samples[i] *= in * out;
    }
  }
}

bool AudioRenderer::StartSink() {
  int failures = g_failed_sink_starts.load();
  while (failures > 0) {
    if (g_failed_sink_starts.compare_exchange_weak(failures, failures - 1)) {
      LOGW("audio device failed to start (testing)");
      return false;
    }
  }
  return sink_->Start();
}

void AudioRenderer::PullForStalledDevice(int64_t now) {
  int64_t playout_time;
  int frames;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!playing_) {
      return;
    }
    if (stalled_playout_time_ == kNoTimestamp) {
      if (now - device_pull_time_ < kDeviceTimeout) {
        return;
      }
      LOGW("audio device pulled nothing for %lld ms; playing on without it",
           static_cast<long long>((now - device_pull_time_) / kMicrosPerMilli));
      stalled_playout_time_ = now;
      device_playout_end_ = kNoTimestamp;
    }
    playout_time = stalled_playout_time_;
    frames = static_cast<int>((now + kStalledDeviceLead - playout_time) *
                              format_.sample_rate / kMicrosPerSecond);
    if (frames <= 0) {
      return;
    }
    stalled_playout_time_ +=
        static_cast<int64_t>(frames) * kMicrosPerSecond / format_.sample_rate;
  }
  Render(nullptr, frames, playout_time, false);
}

void AudioRenderer::SetVolume(float volume) {
  std::lock_guard<std::mutex> lock(mutex_);
  gain_.SetVolume(volume, RampFramesLocked());
}

void AudioRenderer::Fade(float volume, int64_t duration) {
  std::lock_guard<std::mutex> lock(mutex_);
  gain_.SetVolume(volume, std::max<int64_t>(duration, 0) * format_.sample_rate /
                              kMicrosPerSecond);
}

void AudioRenderer::SetGain(float gain, float peak) {
  std::lock_guard<std::mutex> lock(mutex_);
  gain_.SetGain(gain, peak, RampFramesLocked());
}

void AudioRenderer::GetPlayedSamples(int64_t time, float* out, int frames) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!tap_.initialized()) {
    tap_.Initialize(format_.sample_rate,
                    static_cast<int>(kTapDuration * format_.sample_rate /
                                     kMicrosPerSecond));
  }
  tap_until_ = NowMicros() + kTapLinger;
  tap_.Read(time, out, frames);
}

void AudioRenderer::SetRate(double rate) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (rate == rate_) {
    return;
  }
  // Use the old WSOLA state for the fade, then start the new rate at
  // the input position the fade reached.
  if (playing_) {
    FadeOutLocked(true);
    fade_in_frames_ = 0;
  }
  algorithm_.SetPlaybackRate(rate);
  rate_ = rate;
}

bool AudioRenderer::HasEnoughData() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return end_of_stream_ || BufferedDurationLocked() >= kPrerollDuration;
}

bool AudioRenderer::IsStarved() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return algorithm_.BufferedFrames() == 0 && !end_of_stream_;
}

bool AudioRenderer::Ended() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return InputDrainedLocked() && NowMicros() >= device_playout_end_;
}

bool AudioRenderer::InputDrainedLocked() const {
  if (fade_out_offset_ < fade_out_frames_) {
    return false;
  }
  return (end_of_stream_ && algorithm_.BufferedFrames() == 0) ||
         FramesBeforeEndLocked(rate_) == 0;
}

void AudioRenderer::UpdateDrainedClockLocked() {
  if (playing_ && !live_ && InputDrainedLocked()) {
    // If there is no PCM at the new rate, switch the clock for the
    // remaining video as soon as the old audio has played.
    clock_->ClearMaxTime();
    clock_->SetRate(rate_, device_playout_end_);
  }
}

void AudioRenderer::SetEndTime(int64_t time) {
  std::lock_guard<std::mutex> lock(mutex_);
  end_time_ = time;
}

int AudioRenderer::FramesBeforeEndLocked(double rate) const {
  const int64_t next = algorithm_.NextOutputTimestamp();
  if (end_time_ == kNoTimestamp || next == kNoTimestamp) {
    return INT_MAX;
  }
  const double frames = static_cast<double>(end_time_ - next) *
                        format_.sample_rate / kMicrosPerSecond / rate;
  return static_cast<int>(std::clamp(frames, 0.0, double{INT_MAX}));
}

bool AudioRenderer::HasDataFor(int64_t duration) const {
  // Past what it outputs, WSOLA needs a search interval and a window
  // (audio_renderer_algorithm.cc).
  constexpr int64_t kWsolaLookahead = 100 * kMicrosPerMilli;
  std::lock_guard<std::mutex> lock(mutex_);
  return end_of_stream_ || failed_ ||
         BufferedDurationLocked() >=
             std::min(duration + kWsolaLookahead, kMaxBufferedDuration / 2);
}

bool AudioRenderer::Blocked() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return waiting_ || failed_;
}

bool AudioRenderer::HasError() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return failed_;
}

int64_t AudioRenderer::buffered_duration() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return BufferedDurationLocked();
}

const char* AudioRenderer::decoder_name() const {
  // Set before the decode thread starts and never changed.
  return decoder_ ? decoder_->name() : "none";
}

// static
void AudioRenderer::StallDevicesForTesting(bool stalled) {
  g_devices_stalled = stalled;
}

// static
void AudioRenderer::FailSinkStartsForTesting(int count) {
  g_failed_sink_starts = count;
}

int64_t AudioRenderer::BufferedDurationLocked() const {
  if (live_) {
    return live_frames_ * kMicrosPerSecond / format_.sample_rate;
  }
  return static_cast<int64_t>(algorithm_.BufferedFrames()) * kMicrosPerSecond /
         format_.sample_rate;
}

}  // namespace lychee
