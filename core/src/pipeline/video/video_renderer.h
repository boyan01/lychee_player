#ifndef LYCHEE_PIPELINE_VIDEO_VIDEO_RENDERER_H_
#define LYCHEE_PIPELINE_VIDEO_VIDEO_RENDERER_H_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "media/frame_converter.h"
#include "media/video_decoder.h"
#include "media/video_device.h"
#include "pipeline/media_clock.h"
#include "pipeline/packet_queue.h"
#include "pipeline/video/decode_order_timestamps.h"
#include "pipeline/video/frame_rate_estimator.h"
#include "pipeline/video/video_renderer_algorithm.h"
#include "pipeline/video/vsync_estimator.h"

namespace lychee {

// Decodes video on its own thread and hands out the frame that should be on
// screen for a given display time. The caller drives presentation (e.g. from
// the UI toolkit's vsync), so frames are pulled, not pushed. Frames are
// chosen by VideoRendererAlgorithm, once per vsync.
//
// A hardware decoder can hang. Stop() aborts it (VideoDecoder::Abort()),
// which ends a decoder waiting in a loop of its own (MediaCodec), but not
// one blocked in the driver, where nothing interrupts it (VideoToolbox's
// VP9 on Intel Macs, NVIDIA's VAAPI). Stop() then gives up on the decode
// thread instead of joining it, and Ptr's deleter leaves the renderer to
// that thread, which deletes it if the decoder ever returns.
class VideoRenderer {
 public:
  struct Deleter {
    void operator()(VideoRenderer* renderer) const;
  };
  using Ptr = std::unique_ptr<VideoRenderer, Deleter>;

  // |rotate_surface_frames|: see CreateVideoDecoders().
  static Ptr Create(MediaClock* clock,
                    uint32_t accepted_storage,
                    bool rotate_surface_frames);

  // Tries the decoders in order and keeps the first that accepts |config|.
  // The ones after it stay as fallbacks for a decoder that fails before its
  // first frame (a hardware decoder rejecting a profile it opened for).
  // |surface| is the retained lychee_player_set_video_surface() window.
  bool Initialize(const VideoConfig& config,
                  bool allow_hardware,
                  const VideoDevice& device,
                  const std::shared_ptr<void>& surface,
                  PacketQueue* queue,
                  std::string* error);
  // Passes a new surface to the decoder.
  void SetVideoSurface(std::shared_ptr<void> surface);
  // The device the decoders were created for.
  const VideoDevice& device() const { return device_; }
  void Start();
  // The packet queue must be aborted first so the decode thread can exit.
  // Returns once the thread has, or once it has been in one decoder call
  // for kHungDecoderTimeout: then the thread is left behind.
  void Stop();

  // After a seek: drops queued frames, and frames before |start_time| that
  // are still to be decoded. |continue_shown|: also those up to the end of
  // the frame on screen, for a resync that should not show frames again
  // (callers pull frames for display times ahead of the clock).
  void Flush(uint64_t generation,
             int64_t start_time,
             bool continue_shown,
             bool exact_start = false);
  // Where the frame on screen ends, or kNoTimestamp if none or stale.
  int64_t shown_end() const;
  // PTS of the last frame handed out, optionally requiring |storage|.
  // Returns kNoTimestamp if it is stale, unavailable, or a different type.
  int64_t last_acquired_pts(
      std::optional<VideoFrameStorage> storage = std::nullopt) const;
  // Replays the displayed frame from the queue's consumed packets.
  bool ReplaySurfaceFrame(uint64_t generation, int64_t pts);
  // A renderer replacing another: what it showed, for Flush().
  void ContinueFrom(int64_t shown_end);

  // A frame is ready to show, or there is nothing left to decode.
  bool HasEnoughData() const;
  // Nothing queued while more frames are expected.
  bool IsStarved() const;
  // The last frame has been shown for its full duration.
  bool Ended(int64_t media_time) const;
  // Playback ends at |time| (kNoTimestamp: at the end of the stream): later
  // frames are neither shown nor decoded ahead. Cleared by Flush().
  void SetEndTime(int64_t time);
  // A decoded frame lasts past |media_time|, the queue is full, or the
  // stream ended. For SettledForTesting().
  bool HasFramesUntil(int64_t media_time) const;
  // The decode thread takes no more packets until frames are pulled: it
  // waits for queue space, or it failed. For SettledForTesting().
  bool Blocked() const;
  // The decoder failed for good; decoding has stopped.
  bool HasError() const;
  // A hardware decoder failed after its first frame, which is how a lost
  // device shows (a GPU reset, MediaCodec reclaiming the codec). Decoding
  // has stopped; a new renderer can take over at the current position.
  bool DecoderLost() const;
  // A hardware decoder accepted the stream but failed before its first frame.
  bool InitialHardwareFailed() const;
  // Makes the decoder count as lost at the next packet, for tests.
  void SimulateDecoderLossForTesting() { simulate_loss_ = true; }
  // A hardware decoder has been in one call for kHungDecoderTimeout while
  // at most one decoded frame was left to show or the clock ran: frames
  // that wait could be holding its output buffers. Called periodically;
  // both count from the first call that sees them.
  bool DecoderHung(bool clock_running);
  // Makes the decoder hang at the next packet until Stop() gives up on it,
  // as a hardware decoder that never returns, for tests.
  void SimulateDecoderHangForTesting() { simulate_hang_ = true; }
  // Software decoders refuse every stream while set, as Android's do 4K
  // HEVC Main 10, for tests. In every renderer.
  static void RefuseSoftwareDecodersForTesting(bool refuse);
  // Fail this many hardware decoders before their first output, for tests.
  static void FailInitialHardwareDecodersForTesting(int count);
  // Hang the next replacement of an initially failing hardware decoder.
  static void HangInitialHardwareReplacementForTesting();
  // Coded size of the frame last handed out by Acquire(); false before the
  // first. Streams can change resolution midway (adaptive streaming).
  bool shown_size(int* width, int* height) const;

  // When nobody has pulled a frame for a while (the app is in the
  // background, its view hidden), drops the frames already past |now|
  // (NowMicros()) without counting them as dropped, so decoding keeps up
  // with the clock and the pull resumes at the clock's position. Chromium's
  // VideoFrameCompositor renders in the background the same way, after
  // 250 ms without a vsync (media/renderers/video_renderer_impl.cc does not
  // count those drops). Called periodically.
  void ExpireFramesWhileHidden(int64_t now);

  bool HasNewFrame(int64_t display_time);
  // |present| receives the VideoFrame::present of a frame handed out for
  // the first time, for the caller to run with |display_time| once it holds
  // no lock: MediaCodec's release waits on the codec. Empty otherwise.
  std::shared_ptr<VideoFrame> Acquire(int64_t display_time,
                                      std::function<void(int64_t)>* present);

  const char* decoder_name() const;
  bool is_hardware() const;
  struct Counts {
    // Frames handed out by Acquire(), and frames skipped there because a
    // later one was due.
    int64_t rendered = 0;
    int64_t dropped = 0;
    // Frames the decoder output for the current generation, including
    // those before a seek target that are never queued.
    int64_t decoded = 0;
  };
  Counts counts() const;
  // Moving average, over about the last 16 frames shown while the clock
  // ran, of how far each frame's pts was ahead of the clock at the display
  // time it was first acquired for (negative: behind). Within a frame
  // duration of 0 while in sync; mpv's avsync. 0 before any.
  int64_t average_offset() const;
  // Moving average of the time Decode() takes per packet.
  int64_t average_decode_time() const;
  // Frames per second: the container's, else measured from the decoded
  // frames (FrameRateEstimator); 0 if unknown.
  double frame_rate() const;
  // The video's H.273 transfer characteristics (16 PQ, 18 HLG; 2 if
  // unspecified): the container's, else the decoder's.
  int color_transfer() const;

 private:
  VideoRenderer(MediaClock* clock,
                uint32_t accepted_storage,
                bool rotate_surface_frames);
  // Only through Deleter, or by an abandoned decode thread.
  ~VideoRenderer() = default;

  // Makes the next candidate that accepts |config_| the decoder.
  bool InitializeNextDecoder(std::string* error);
  void DecodeLoop();
  // Decodes |packet|, falling back to the next decoder if this one fails
  // before its first frame. |waited| accumulates time spent in OnFrame().
  // Decodes the packets |timestamps_| releases for |packet|.
  bool DecodeTimed(const std::shared_ptr<EncodedPacket>& packet,
                   uint64_t generation,
                   int64_t* waited);
  bool Decode(const std::shared_ptr<EncodedPacket>& packet,
              uint64_t generation,
              int64_t* waited);
  void OnFrame(std::shared_ptr<VideoFrame> frame, uint64_t generation);
  void FlushFramesLocked(uint64_t generation,
                         int64_t start_time,
                         bool exact_start);
  std::shared_ptr<VideoFrame> Adapt(const std::shared_ptr<VideoFrame>& frame);
  // The frame to show at |display_time|. Runs the algorithm once per vsync
  // interval; later calls within the same interval get the same answer.
  std::shared_ptr<VideoFrame> SelectFrameLocked(int64_t display_time);
  // Nothing has pulled frames for a while (since the start if nothing ever
  // did): the caller is not showing video, e.g. a view in the background.
  bool HiddenLocked(int64_t now) const;

  MediaClock* const clock_;
  const uint32_t accepted_storage_;
  const bool rotate_surface_frames_;
  VideoDevice device_;
  PacketQueue* queue_ = nullptr;
  VideoConfig config_;
  // Replaced only on the decode thread (or before it starts), under
  // |mutex_|; other threads read it under |mutex_|.
  std::unique_ptr<VideoDecoder> decoder_;
  // Decode thread only: the decoders still to try, whether |decoder_| has
  // produced a frame, and until it has, the packets it was given since the
  // last flush, to replay into the next one (as Chromium's DecoderStream).
  std::vector<std::unique_ptr<VideoDecoder>> candidates_;
  size_t candidate_index_ = 0;
  size_t active_candidate_index_ = 0;
  bool retried_initial_hardware_ = false;
  bool decoder_has_output_ = false;
  std::vector<std::shared_ptr<EncodedPacket>> unconfirmed_packets_;
  // Decode thread only: display times for streams that have only decode
  // times.
  DecodeOrderTimestamps timestamps_;
  std::unique_ptr<FrameConverter> converter_;
  std::thread thread_;
  bool logged_unsupported_frame_ = false;

  mutable std::mutex mutex_;
  std::shared_ptr<void> surface_;
  bool initial_hardware_failed_ = false;
  bool replacing_hardware_ = false;
  std::condition_variable condition_;
  VideoRendererAlgorithm algorithm_;
  // The algorithm's choice for the vsync at |selected_vsync_|, and
  // whether it is the first frame after a flush, shown however late.
  std::shared_ptr<VideoFrame> selected_;
  bool selected_first_ = false;
  int64_t selected_vsync_ = kNoTimestamp;
  VsyncEstimator vsync_estimator_;
  // NowMicros() of the last HasNewFrame() or Acquire().
  int64_t last_pull_ = kNoTimestamp;
  const int64_t created_;
  // The frame last handed out by Acquire().
  std::shared_ptr<VideoFrame> current_;
  // |current_| predates the last seek; replace it as soon as possible.
  bool current_stale_ = true;
  // No frame has been selected since the last flush.
  bool first_frame_pending_ = true;
  uint64_t generation_ = 0;
  int64_t start_time_ = kNoTimestamp;
  // Re-presenting a frame: skip by its start PTS, even if durations overlap.
  bool exact_start_ = false;
  // ContinueFrom(), until the first flush.
  int64_t inherited_shown_end_ = kNoTimestamp;
  int64_t end_time_ = kNoTimestamp;
  bool end_of_stream_ = false;
  bool failed_ = false;
  bool decoder_lost_ = false;
  // OnFrame() waits for queue space or for the end time to go.
  bool waiting_ = false;
  std::atomic<bool> simulate_loss_{false};
  std::atomic<bool> simulate_hang_{false};
  // MonotonicMicros() when the decode thread entered the decoder call it is
  // in, not counting OnFrame(); 0 outside one.
  std::atomic<int64_t> in_decoder_since_{0};
  // MonotonicMicros() since when DecoderHung() has seen the queue drained,
  // and the clock running.
  int64_t drained_since_ = kNoTimestamp;
  int64_t running_since_ = kNoTimestamp;
  bool stopped_ = false;
  // The decode thread has exited; Stop() gave up on it; Deleter left the
  // renderer to it.
  bool exited_ = false;
  bool abandoned_ = false;
  bool released_ = false;
  int shown_width_ = 0;
  int shown_height_ = 0;
  Counts counts_;
  int64_t average_offset_ = 0;
  int64_t average_decode_time_ = 0;
  FrameRateEstimator frame_rate_estimator_;
};

}  // namespace lychee

#endif  // LYCHEE_PIPELINE_VIDEO_VIDEO_RENDERER_H_
