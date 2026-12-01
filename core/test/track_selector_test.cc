#include "pipeline/player/track_selector.h"

#include "test.h"

namespace lychee {
namespace {

MediaInfo MakeGroupedMediaInfo() {
  MediaInfo info;
  // Stream 0, 1: video variants in audio groups 0 and 1.
  for (int i = 0; i < 2; ++i) {
    StreamInfo v;
    v.index = i;
    v.type = MediaType::kVideo;
    v.audio_group = i;
    v.video.codec = VideoCodec::kH264;
    v.video.codec_name = "h264";
    v.video.width = 640 * (i + 1);
    v.video.height = 360 * (i + 1);
    info.streams.push_back(v);
  }
  // Group 0: stream 2 (en main), stream 3 (ja main)
  // Group 1: stream 4 (en main), stream 5 (ja main)
  const char* langs[2] = {"en", "ja"};
  for (int g = 0; g < 2; ++g) {
    for (int l = 0; l < 2; ++l) {
      StreamInfo a;
      a.index = 2 + g * 2 + l;
      a.type = MediaType::kAudio;
      a.audio_group = g;
      a.language = langs[l];
      a.role = TrackRole::kMain;
      a.audio.codec = AudioCodec::kAAC;
      a.audio.codec_name = "aac";
      a.audio.sample_rate = 48000;
      a.audio.channels = 2;
      info.streams.push_back(a);
    }
  }
  info.default_video_stream = 0;
  info.default_audio_stream = 2;
  info.audio_group_defaults = {2, 4};
  return info;
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(TrackSelector, VariantSelectionAndBitrateCap) {
  TrackSelector selector;
  const MediaInfo info = MakeGroupedMediaInfo();
  std::vector<VariantInfo> variants = {
      {500000, 640, 360, 30.0, "avc1", /*stream=*/0, /*adaptive=*/false},
      {2000000, 1280, 720, 30.0, "avc1", /*stream=*/1, /*adaptive=*/false},
  };
  selector.AdoptItemVariants(variants);

  EXPECT_EQ(selector.InitialVideoStream(info, true), 1);
  EXPECT_EQ(selector.InitialVideoStream(info, false), -1);

  selector.SetMaxBitrate(1000000);
  EXPECT_EQ(selector.DesiredVideoStream(), 0);
  EXPECT_EQ(selector.InitialVideoStream(info, true), 0);

  EXPECT_TRUE(selector.SelectVariant(1));
  EXPECT_EQ(selector.DesiredVideoStream(), 1);
  EXPECT_TRUE(!selector.SelectVariant(5));
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(TrackSelector, AudioGroupPairingAndVariantSwitchHistory) {
  TrackSelector selector;
  const MediaInfo info = MakeGroupedMediaInfo();
  std::vector<VariantInfo> variants = {
      {500000, 640, 360, 30.0, "avc1", /*stream=*/0, /*adaptive=*/true},
      {2000000, 1280, 720, 30.0, "avc1", /*stream=*/0, /*adaptive=*/true},
  };
  selector.AdoptItemVariants(variants);

  // Explicit preference for Japanese audio in group 0 (stream 3) maps to
  // Japanese audio in group 1 (stream 5) when switching to video stream 1.
  selector.SetAudioPreference(3);
  EXPECT_EQ(selector.AudioForVideo(info, 1, 2), 5);
  EXPECT_EQ(selector.AudioForVideo(info, 1, -1, 2), -1);

  selector.RecordVariantSwitch(100, 0, 0);
  selector.RecordVariantSwitch(500, 1, 200);
  EXPECT_EQ(selector.PlayingVariant(200), 0);
  EXPECT_EQ(selector.PlayingBandwidth(200), 500000);
  EXPECT_EQ(selector.PlayingVariant(600), 1);

  int changed_variant = -1;
  int64_t changed_bw = 0;
  EXPECT_TRUE(
      selector.ConsumeVariantChange(600, &changed_variant, &changed_bw));
  EXPECT_EQ(changed_variant, 1);
  EXPECT_EQ(changed_bw, 2000000);
  EXPECT_TRUE(
      !selector.ConsumeVariantChange(700, &changed_variant, &changed_bw));

  ExternalSubtitleManager external;
  const std::vector<TrackInfo> tracks =
      selector.BuildTracks(info, external, 0, 3, -1);
  EXPECT_EQ(tracks.size(), size_t{6});
  EXPECT_TRUE(tracks[0].selected);
  EXPECT_TRUE(tracks[3].selected);

  const auto snap = selector.VariantInfoAt(1, info, external, 600);
  EXPECT_TRUE(snap.has_value());
  if (snap) {
    EXPECT_EQ(snap->track, 0);
    EXPECT_TRUE(snap->playing);
    EXPECT_TRUE(!snap->selected);
  }
}

}  // namespace
}  // namespace lychee
