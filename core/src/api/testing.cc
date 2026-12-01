#include "api/testing.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "api/c_api_internal.h"
#include "backends/builtin/null_audio_sink.h"
#include "base/time.h"
#include "media/factory.h"
#include "media/util/annexb.h"
#include "pipeline/audio/audio_renderer.h"
#include "pipeline/player/player.h"
#include "pipeline/video/video_renderer.h"

extern "C" {

void lychee_testing_enable_virtual_time(void) {
  lychee::EnableVirtualTime();
}

void lychee_testing_enable_null_audio(void) {
  lychee::UseNullAudioSinkForTesting();
}

void lychee_testing_render_audio(void) {
  lychee::NullAudioSink::RenderAll(lychee::NowMicros());
}

void lychee_testing_set_time(int64_t now_us) {
  lychee::SetVirtualTime(now_us);
  lychee_testing_render_audio();
}

int32_t lychee_testing_player_settled(lychee_player* player,
                                      int64_t until_us) {
  return player->player->SettledForTesting(until_us) ? 1 : 0;
}

void lychee_testing_lose_video_decoder(lychee_player* player) {
  player->player->LoseVideoDecoderForTesting();
}

void lychee_testing_hang_video_decoder(lychee_player* player) {
  player->player->HangVideoDecoderForTesting();
}

void lychee_testing_refuse_software_video(int32_t refuse) {
  lychee::VideoRenderer::RefuseSoftwareDecodersForTesting(refuse != 0);
}

void lychee_testing_fail_initial_hardware_video(int32_t count) {
  lychee::VideoRenderer::FailInitialHardwareDecodersForTesting(count);
}

void lychee_testing_hang_initial_hardware_replacement(void) {
  lychee::VideoRenderer::HangInitialHardwareReplacementForTesting();
}

void lychee_testing_stall_audio_devices(int32_t stalled) {
  lychee::AudioRenderer::StallDevicesForTesting(stalled != 0);
}

void lychee_testing_fail_audio_starts(int32_t count) {
  lychee::AudioRenderer::FailSinkStartsForTesting(count);
}

int64_t lychee_testing_first_sound_us(void) {
  const int64_t time = lychee::NullAudioSink::FirstSound();
  return time == lychee::kNoTimestamp ? INT64_MIN : time;
}

int64_t lychee_testing_last_playout_end_us(void) {
  const int64_t time = lychee::NullAudioSink::LastPlayoutEnd();
  return time == lychee::kNoTimestamp ? INT64_MIN : time;
}

void lychee_testing_capture_audio(void) {
  lychee::NullAudioSink::StartCapture();
}

int32_t lychee_testing_write_captured_audio(const char* wav_path) {
  return wav_path && lychee::NullAudioSink::WriteCapture(wav_path) ? 0 : -1;
}

}  // extern "C"

struct lychee_testing_live_source {
  std::unique_ptr<lychee::Demuxer> demuxer;
  // Per lychee_track_type: the stream, or -1.
  int stream[3] = {-1, -1, -1};
  lychee::AnnexBConverter converter;
  std::vector<uint8_t> audio_config;
  std::vector<uint8_t> data;
};

extern "C" {

lychee_testing_live_source* lychee_testing_live_source_open(const char* url) {
  auto source = std::make_unique<lychee_testing_live_source>();
  source->demuxer = lychee::CreateDemuxer();
  std::string error;
  if (!source->demuxer || !url || !source->demuxer->Open(url, &error)) {
    return nullptr;
  }
  const lychee::MediaInfo& info = source->demuxer->media_info();
  std::vector<int> streams;
  if (info.default_video_stream >= 0) {
    const lychee::VideoConfig& video =
        info.streams[info.default_video_stream].video;
    if (source->converter.Initialize(video)) {
      source->stream[LYCHEE_TRACK_VIDEO] = info.default_video_stream;
      streams.push_back(info.default_video_stream);
    }
  }
  if (info.default_audio_stream >= 0) {
    const lychee::AudioConfig& audio =
        info.streams[info.default_audio_stream].audio;
    if (audio.codec == lychee::AudioCodec::kAAC ||
        audio.codec == lychee::AudioCodec::kALAC) {
      source->stream[LYCHEE_TRACK_AUDIO] = info.default_audio_stream;
      source->audio_config = audio.extradata;
      streams.push_back(info.default_audio_stream);
    }
  }
  source->demuxer->SetEnabledStreams(streams);
  return source.release();
}

int32_t lychee_testing_live_source_track(lychee_testing_live_source* source,
                                         int32_t type,
                                         lychee_live_track* track) {
  if ((type != LYCHEE_TRACK_VIDEO && type != LYCHEE_TRACK_AUDIO) ||
      source->stream[type] < 0) {
    return -1;
  }
  const lychee::StreamInfo& info =
      source->demuxer->media_info().streams[source->stream[type]];
  lychee_live_track result = {};
  result.type = type;
  if (type == LYCHEE_TRACK_VIDEO) {
    result.codec = info.video.codec == lychee::VideoCodec::kHEVC
                       ? LYCHEE_CODEC_HEVC
                       : LYCHEE_CODEC_H264;
    result.width = info.video.width;
    result.height = info.video.height;
  } else {
    result.codec = info.audio.codec == lychee::AudioCodec::kAAC
                       ? LYCHEE_CODEC_AAC
                       : LYCHEE_CODEC_ALAC;
    result.sample_rate = info.audio.sample_rate;
    result.channels = info.audio.channels;
    result.config = source->audio_config.data();
    result.config_size = static_cast<int32_t>(source->audio_config.size());
  }
  lychee::api::CopyOut(result, track);
  return 0;
}

int32_t lychee_testing_live_source_read(lychee_testing_live_source* source,
                                        lychee_live_packet* packet,
                                        int64_t* send_time_us) {
  for (;;) {
    lychee::EncodedPacket read;
    if (source->demuxer->Read(&read) != lychee::DemuxerReadResult::kOk) {
      return -1;
    }
    if (!read.buffer || read.pts == lychee::kNoTimestamp) {
      continue;
    }
    int32_t type = 0;
    source->data.clear();
    if (read.stream_index == source->stream[LYCHEE_TRACK_VIDEO]) {
      type = LYCHEE_TRACK_VIDEO;
      if (!source->converter.Convert(read.buffer->data(), read.size(),
                                     read.keyframe, &source->data)) {
        continue;
      }
    } else if (read.stream_index == source->stream[LYCHEE_TRACK_AUDIO]) {
      type = LYCHEE_TRACK_AUDIO;
      source->data.assign(read.buffer->data(),
                          read.buffer->data() + read.size());
    } else {
      continue;
    }
    packet->type = type;
    packet->pts_us = read.pts;
    packet->data = source->data.data();
    packet->size = static_cast<int32_t>(source->data.size());
    *send_time_us = read.dts != lychee::kNoTimestamp ? read.dts : read.pts;
    return 0;
  }
}

void lychee_testing_live_source_close(lychee_testing_live_source* source) {
  delete source;
}

}  // extern "C"
