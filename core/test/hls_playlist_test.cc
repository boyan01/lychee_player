#include <string>

#include "backends/demuxers/hls/hls_demuxer.h"
#include "backends/demuxers/hls/hls_playlist.h"
#include "base/url.h"
#include "test.h"

namespace lychee {

TEST(MediaPlaylist, ResolvesUrls) {
  const std::string base = "http://a.example/b/c/index.m3u8?token=1";
  EXPECT_EQ(ResolveUrl(base, "seg0.ts"),
            std::string("http://a.example/b/c/seg0.ts"));
  EXPECT_EQ(ResolveUrl(base, "../d/seg.ts?x=2"),
            std::string("http://a.example/b/d/seg.ts?x=2"));
  EXPECT_EQ(ResolveUrl(base, "./e/./f/../g.ts"),
            std::string("http://a.example/b/c/e/g.ts"));
  EXPECT_EQ(ResolveUrl(base, "/root.ts"),
            std::string("http://a.example/root.ts"));
  EXPECT_EQ(ResolveUrl(base, "//cdn.example/x.ts"),
            std::string("http://cdn.example/x.ts"));
  EXPECT_EQ(ResolveUrl(base, "https://o.example/y.ts"),
            std::string("https://o.example/y.ts"));
  EXPECT_EQ(ResolveUrl(base, "../../../../z.ts"),
            std::string("http://a.example/z.ts"));
  EXPECT_EQ(ResolveUrl("http://a.example", "s.ts"),
            std::string("http://a.example/s.ts"));
  EXPECT_EQ(ResolveUrl("/tmp/media/hls/index.m3u8", "../r.ts"),
            std::string("/tmp/media/r.ts"));
  EXPECT_EQ(ResolveUrl("file:///tmp/hls/index.m3u8", "s.ts"),
            std::string("file:///tmp/hls/s.ts"));
}

TEST(MediaPlaylist, ParsesMediaPlaylists) {
  const std::string text =
      "\xEF\xBB\xBF#EXTM3U\r\n"
      "#EXT-X-VERSION:4\n"
      "#EXT-X-TARGETDURATION:6\n"
      "#EXT-X-MEDIA-SEQUENCE:100\n"
      "#EXT-X-DISCONTINUITY-SEQUENCE:7\n"
      "#EXTINF:5.005,title, with comma\n"
      "#EXT-X-BYTERANGE:1000@200\n"
      "media.ts\n"
      "#EXTINF:4.5,\n"
      "#EXT-X-BYTERANGE:500\n"
      "media.ts\n"
      "#EXT-X-DISCONTINUITY\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\",IV=0x1\n"
      "#EXTINF:6,\n"
      "next.ts\n"
      "#EXT-X-KEY:METHOD=NONE\n"
      "#EXTINF:6.,\n"
      "last.ts\n"
      "#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"skd://k\"\n"
      "#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"720@16\"\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"/"
      "k2\",IV=0X00112233445566778899AABBCCDDEEFF\n"
      "#EXTINF:2,\n"
      "frag.m4s\n";
  MediaPlaylist playlist;
  std::string error;
  EXPECT_TRUE(
      ParseHlsPlaylist(text, "http://h/p/list.m3u8", &playlist, &error));
  EXPECT_TRUE(!playlist.master);
  EXPECT_TRUE(!playlist.ended);
  EXPECT_EQ(playlist.target_duration, 6000000);
  EXPECT_EQ(playlist.segments.size(), 5u);
  const MediaSegment& first = playlist.segments[0];
  EXPECT_EQ(first.url, std::string("http://h/p/media.ts"));
  EXPECT_EQ(first.duration, 5005000);
  EXPECT_EQ(first.sequence, 100);
  EXPECT_EQ(first.discontinuity, 7);
  EXPECT_EQ(first.offset, 200);
  EXPECT_EQ(first.length, 1000);
  // A range without an offset follows the previous one.
  EXPECT_EQ(playlist.segments[1].offset, 1200);
  EXPECT_EQ(playlist.segments[1].length, 500);
  EXPECT_EQ(playlist.segments[1].duration, 4500000);
  EXPECT_EQ(playlist.segments[2].discontinuity, 8);
  const SegmentKey& key = playlist.segments[2].key;
  EXPECT_TRUE(key.method == SegmentKey::Method::kAes128);
  EXPECT_EQ(key.url, std::string("http://h/p/key.bin"));
  EXPECT_TRUE(key.has_iv);
  EXPECT_EQ(key.iv[15], 1);
  EXPECT_EQ(key.iv[14], 0);
  EXPECT_EQ(playlist.segments[2].offset, -1);
  EXPECT_TRUE(!playlist.segments[2].initialization);
  EXPECT_TRUE(playlist.segments[3].key.method == SegmentKey::Method::kNone);
  // The map takes the key before it, the segment the one after.
  const MediaSegment& fragment = playlist.segments[4];
  EXPECT_TRUE(fragment.initialization);
  EXPECT_EQ(fragment.map.url, std::string("http://h/p/init.mp4"));
  EXPECT_EQ(fragment.map.offset, 16);
  EXPECT_EQ(fragment.map.length, 720);
  EXPECT_TRUE(fragment.map.key.method == SegmentKey::Method::kOther);
  EXPECT_TRUE(fragment.key.method == SegmentKey::Method::kAes128);
  EXPECT_EQ(fragment.key.url, std::string("http://h/k2"));
  EXPECT_EQ(fragment.key.iv[0], 0x00);
  EXPECT_EQ(fragment.key.iv[1], 0x11);
  EXPECT_EQ(fragment.key.iv[15], 0xff);
  uint8_t iv[16];
  SegmentIv(fragment.key, 7, iv);
  EXPECT_EQ(iv[1], 0x11);
  SegmentIv(playlist.segments[3].key, 0x0102030405060708, iv);
  EXPECT_EQ(iv[7], 0);
  EXPECT_EQ(iv[8], 1);
  EXPECT_EQ(iv[15], 8);
  EXPECT_EQ(playlist.segments[3].sequence, 103);
  EXPECT_EQ(playlist.segments[3].duration, 6000000);

  EXPECT_TRUE(
      ParseHlsPlaylist("#EXTM3U\n#EXT-X-PLAYLIST-TYPE:VOD\n#EXTINF:1,\na.ts\n",
                       "x", &playlist, &error));
  EXPECT_TRUE(playlist.ended);
  EXPECT_TRUE(!playlist.event);
  EXPECT_TRUE(ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-PLAYLIST-TYPE:EVENT\n#EXTINF:1,\na.ts\n", "x", &playlist,
      &error));
  EXPECT_TRUE(playlist.event);
  EXPECT_TRUE(!playlist.ended);
  EXPECT_TRUE(!ParseHlsPlaylist("<html>", "x", &playlist, &error));
  EXPECT_TRUE(!ParseHlsPlaylist("", "x", &playlist, &error));
}

TEST(MediaPlaylist, PicksVariants) {
  const std::string text =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"en\",URI=\"audio.m3u8\","
      "CHARACTERISTICS=\"public.accessibility.describes-video\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"Main\",LANGUAGE=\"fr\","
      "DEFAULT=YES\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"s\",NAME=\"SDH\",FORCED=YES,"
      "CHARACTERISTICS=\"public.accessibility.transcribes-spoken-dialog,"
      "public.accessibility.describes-music-and-sound\",URI=\"s.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS=\"avc1."
      "64001e,mp4a.40.2\",FRAME-RATE=29.970\n"
      "low.m3u8\n"
      "#EXT-X-I-FRAME-STREAM-INF:BANDWIDTH=90000,URI=\"iframes.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080,CODECS=\"hvc1."
      "2.4.L123.B0,mp4a.40.2\",AUDIO=\"a\"\n"
      "high/index.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=9000000,RESOLUTION=3840x2160,CODECS=\"vp09."
      "00.50.08\"\n"
      "uhd.m3u8\n";
  MediaPlaylist playlist;
  std::string error;
  EXPECT_TRUE(
      ParseHlsPlaylist(text, "http://h/master.m3u8", &playlist, &error));
  EXPECT_TRUE(playlist.master);
  EXPECT_EQ(playlist.variants.size(), 3u);
  EXPECT_EQ(playlist.variants[1].width, 1920);
  EXPECT_EQ(playlist.variants[1].height, 1080);
  EXPECT_EQ(playlist.variants[1].url, std::string("http://h/high/index.m3u8"));
  EXPECT_EQ(PickSegmentedVariant(playlist.variants), 1);
  EXPECT_TRUE(playlist.variants[0].frame_rate == 29.97);
  EXPECT_TRUE(playlist.variants[1].frame_rate == 0);
  // Capped: the highest within the cap, else the lowest decodable.
  EXPECT_EQ(PickSegmentedVariant(playlist.variants, 5000000), 1);
  EXPECT_EQ(PickSegmentedVariant(playlist.variants, 4999999), 0);
  EXPECT_EQ(PickSegmentedVariant(playlist.variants, 1000), 0);
  EXPECT_EQ(playlist.variants[1].audio, std::string("a"));
  EXPECT_TRUE(playlist.variants[0].audio.empty());
  EXPECT_EQ(playlist.renditions.size(), 3u);
  EXPECT_TRUE(playlist.renditions[0].type == MediaRendition::Type::kAudio);
  EXPECT_EQ(playlist.renditions[0].group, std::string("a"));
  EXPECT_EQ(playlist.renditions[0].url, std::string("http://h/audio.m3u8"));
  EXPECT_TRUE(!playlist.renditions[0].is_default);
  EXPECT_TRUE(playlist.renditions[0].role == TrackRole::kDescription);
  EXPECT_TRUE(playlist.renditions[1].role == TrackRole::kMain);
  EXPECT_TRUE(!playlist.renditions[1].forced);
  EXPECT_TRUE(playlist.renditions[2].forced);
  EXPECT_TRUE(playlist.renditions[2].role == TrackRole::kHearingImpaired);
  // Without URI the variant's own segments carry it.
  EXPECT_TRUE(playlist.renditions[1].url.empty());
  EXPECT_EQ(playlist.renditions[1].language, std::string("fr"));
  EXPECT_TRUE(playlist.renditions[1].is_default);
  EXPECT_TRUE(SegmentedCodecsDecodable("avc1.64001e,mp4a.40.2"));
  EXPECT_TRUE(!SegmentedCodecsDecodable("avc1.64001e,ec-3"));
  // Without CODECS a variant is assumed playable; equal bandwidth goes
  // to the larger picture.
  std::vector<MediaVariant> plain(2);
  plain[0].bandwidth = plain[1].bandwidth = 100;
  plain[0].width = 640;
  plain[0].height = 360;
  plain[1].width = 1280;
  plain[1].height = 720;
  EXPECT_EQ(PickSegmentedVariant(plain), 1);
  plain[0].codecs = plain[1].codecs = "av01.0.08M.08";
  EXPECT_EQ(PickSegmentedVariant(plain), -1);
}

// Test registration allocates before main, as the existing TESTs do.
// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(MediaPlaylist, BoundsCopiesOfLongUrls) {
  // A key URI of 1 MB, which each of 200 short entries would copy.
  std::string text = "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"" +
                     std::string(1 << 20, 'k') + "\"\n";
  for (int i = 0; i < 200; ++i) {
    text += "#EXTINF:1,\ns.ts\n";
  }
  MediaPlaylist playlist;
  std::string error;
  EXPECT_TRUE(!ParseHlsPlaylist(text, "http://h/list.m3u8", &playlist, &error));
  EXPECT_TRUE(error.find("too many bytes") != std::string::npos);

  // Variants past the ones a player could switch between are dropped.
  text = "#EXTM3U\n";
  for (int i = 0; i < 1000; ++i) {
    text += "#EXT-X-STREAM-INF:BANDWIDTH=" + std::to_string(i + 1) + "\nv" +
            std::to_string(i) + ".m3u8\n";
  }
  EXPECT_TRUE(ParseHlsPlaylist(text, "http://h/list.m3u8", &playlist, &error));
  EXPECT_EQ(playlist.variants.size(), 256u);
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(MediaPlaylist, RefusesReferencesItMayNotOpen) {
  MediaPlaylist playlist;
  std::string error;
  const std::string remote = "https://cdn.example/live/index.m3u8";
  for (const char* entry :
       {"#EXTINF:4,\nfile:///etc/hosts\n",
        "#EXT-X-KEY:METHOD=AES-128,URI=\"file:///etc/hosts\"\n#EXTINF:4,\n"
        "s.ts\n",
        "#EXT-X-MAP:URI=\"file:///tmp/init.mp4\"\n#EXTINF:4,\ns.ts\n",
        "#EXT-X-STREAM-INF:BANDWIDTH=1\nfile:///tmp/v.m3u8\n",
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",URI=\"file:///tmp/"
        "a.m3u8\"\n"}) {
    error.clear();
    EXPECT_TRUE(!ParseHlsPlaylist(std::string("#EXTM3U\n") + entry, remote,
                                  &playlist, &error));
    EXPECT_TRUE(error.find("may not open") != std::string::npos);
  }
  // A local playlist may not reach another machine's share either.
  EXPECT_TRUE(!ParseHlsPlaylist(
      "#EXTM3U\n#EXTINF:4,\nfile:////attacker.example/share/s.ts\n",
      "/Users/u/Downloads/index.m3u8", &playlist, &error));
  EXPECT_TRUE(ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k.bin\"\n#EXTINF:4,\n"
      "s.ts\n#EXTINF:4,\nhttps://other.example/t.ts\n",
      remote, &playlist, &error));
  EXPECT_EQ(playlist.segments.size(), 2u);
}

TEST(MediaPlaylist, Detects) {
  const char playlist[] = "#EXTM3U\n#EXT-X-VERSION:3\n";
  const char bom[] = "\xEF\xBB\xBF#EXTM3U\n";
  const char other[] = "#EXT-X-VERSION:3\n";
  EXPECT_TRUE(HlsDemuxer::Detect(reinterpret_cast<const uint8_t*>(playlist),
                                 sizeof(playlist) - 1));
  EXPECT_TRUE(HlsDemuxer::Detect(reinterpret_cast<const uint8_t*>(bom),
                                 sizeof(bom) - 1));
  EXPECT_TRUE(!HlsDemuxer::Detect(reinterpret_cast<const uint8_t*>(other),
                                  sizeof(other) - 1));
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
TEST(MediaPlaylist, ParsesWebVtt) {
  int64_t mpegts = -1;
  std::vector<WebVttCue> cues;
  EXPECT_TRUE(ParseSegmentedWebVtt(
      "\xEF\xBB\xBFWEBVTT - a title\r\n"
      "X-TIMESTAMP-MAP=LOCAL:00:00:01.000,MPEGTS:8589934592\r\n"
      "\r\n"
      "NOTE no cue\n-->\n\n"
      "STYLE\n::cue { color: red }\n\n"
      "1\n00:00:02.500 --> 00:00:04.000 align:start\n<b>Two</b>\nlines\n\n"
      "01:02.000 --> 01:03.500\nShort form\n\n"
      "00:00:05.000 --> 00:00:04.000\nBackwards\n",
      &mpegts, &cues));
  // 2^33 wraps to 0.
  EXPECT_EQ(mpegts, 0);
  EXPECT_EQ(cues.size(), 2u);
  EXPECT_EQ(cues[0].start, 1500000);
  EXPECT_EQ(cues[0].end, 3000000);
  EXPECT_TRUE(cues[0].text == "<b>Two</b>\nlines");
  EXPECT_EQ(cues[1].start, 61000000);
  EXPECT_TRUE(cues[1].text == "Short form");
  EXPECT_TRUE(ParseSegmentedWebVtt("WEBVTT", &mpegts, &cues));
  EXPECT_TRUE(cues.empty());
  EXPECT_TRUE(!ParseSegmentedWebVtt("WEBVTTX\n", &mpegts, &cues));
  EXPECT_TRUE(!ParseSegmentedWebVtt("1\n00:00:01.000 --> 00:00:02.000\nx",
                                    &mpegts, &cues));
}

}  // namespace lychee
