#include <bit>
#include <cmath>
#include <cstring>
#include <vector>
#include "assembly/probing_demuxer.h"
#include "backends/builtin/pcm_audio_decoder.h"
#include "backends/demuxers/audio/adts_demuxer.h"
#include "backends/demuxers/audio/flac_demuxer.h"
#include "backends/demuxers/audio/mp3_demuxer.h"
#include "backends/demuxers/audio/ogg_demuxer.h"
#include "backends/demuxers/audio/wav_demuxer.h"
#include "test.h"

// NOLINTBEGIN(bugprone-throwing-static-initialization)
namespace lychee {
namespace {
using Bytes = std::vector<uint8_t>;
void LE(Bytes* out, uint64_t value, int count) {
  for (int i = 0; i < count; ++i)
    out->push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void Four(Bytes* out, const char* text) {
  out->insert(out->end(), text, text + 4);
}
Bytes Wave(unsigned tag,
           unsigned bits,
           unsigned channels,
           Bytes samples,
           uint32_t mask = 0) {
  Bytes body;
  Four(&body, "WAVE");
  Four(&body, "fmt ");
  LE(&body, tag == 0xfffe ? 40 : 16, 4);
  LE(&body, tag, 2);
  LE(&body, channels, 2);
  LE(&body, 48000, 4);
  LE(&body, uint64_t{48000} * channels * (bits / 8), 4);
  LE(&body, uint64_t{channels} * (bits / 8), 2);
  LE(&body, bits, 2);
  if (tag == 0xfffe) {
    LE(&body, 22, 2);
    LE(&body, bits, 2);
    LE(&body, mask, 4);
    LE(&body, 1, 4);
    LE(&body, 0, 2);
    LE(&body, 0x10, 2);
    body.insert(body.end(), {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71});
  }
  Four(&body, "data");
  LE(&body, samples.size(), 4);
  body.insert(body.end(), samples.begin(), samples.end());
  Bytes out;
  Four(&out, "RIFF");
  LE(&out, body.size(), 4);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}
Bytes Page(uint32_t sequence,
           uint8_t flags,
           uint64_t granule,
           Bytes laces,
           Bytes payload) {
  Bytes p = {'O', 'g', 'g', 'S', 0, flags};
  LE(&p, granule, 8);
  LE(&p, 7, 4);
  LE(&p, sequence, 4);
  LE(&p, 0, 4);
  p.push_back(static_cast<uint8_t>(laces.size()));
  p.insert(p.end(), laces.begin(), laces.end());
  p.insert(p.end(), payload.begin(), payload.end());
  uint32_t crc = 0;
  for (uint8_t byte : p) {
    crc ^= uint32_t(byte) << 24;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc << 1) ^ ((crc & 0x80000000) ? 0x04c11db7 : 0);
  }
  for (int i = 0; i < 4; ++i)
    p[22 + i] = static_cast<uint8_t>(crc >> (8 * i));
  return p;
}
void Append(Bytes* a, const Bytes& b) {
  a->insert(a->end(), b.begin(), b.end());
}
Bytes OpusOgg(uint64_t granule = 960) {
  Bytes head = {'O', 'p', 'u',  's',  'H', 'e', 'a', 'd', 1, 1,
                0,   0,   0x80, 0xbb, 0,   0,   0,   0,   0};
  Bytes out = Page(0, 2, 0, {19}, head);
  Append(&out, Page(1, 0, 0, {8}, {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'}));
  Append(&out, Page(2, 4, granule, {2}, {0xf8, 0}));
  return out;
}
TEST(Audio, WavPcmAndSeek) {
  WavDemuxer d;
  std::string error;
  Bytes samples(size_t{48000} * 2, 0);
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(Wave(1, 16, 1, samples)), &error));
  EXPECT_EQ(d.media_info().duration, 1000000);
  EXPECT_TRUE(d.Seek(500000));
  EncodedPacket p;
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.pts, 500000);
  d.SetEnabledStreams({});
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kEndOfStream);
}
TEST(Audio, WavRejectsInvalidExtensibleLayoutAndTruncation) {
  std::string error;
  WavDemuxer bad_layout;
  EXPECT_TRUE(!bad_layout.Open(
      CreateMemoryDataSource(Wave(0xfffe, 16, 2, Bytes(4), 0x30)), &error));
  WavDemuxer good;
  EXPECT_TRUE(good.Open(
      CreateMemoryDataSource(Wave(0xfffe, 24, 2, Bytes(6), 3)), &error));
  Bytes truncated = Wave(1, 16, 1, Bytes(8));
  truncated.pop_back();
  WavDemuxer bad_data;
  EXPECT_TRUE(
      !bad_data.Open(CreateMemoryDataSource(std::move(truncated)), &error));
}
TEST(Audio, Mp3Id3AndXingRestart) {
  Bytes frame(417, 0);
  frame[0] = 0xff;
  frame[1] = 0xfb;
  frame[2] = 0x90;
  frame[3] = 0;
  memcpy(frame.data() + 36, "Xing", 4);
  frame[43] = 1;
  frame[47] = 2;
  Bytes audio = frame;
  audio[100] = 42;
  memcpy(audio.data() + 36, "data", 4);
  Bytes file = {'I', 'D', '3', 4, 0, 0, 0, 0, 0, 0};
  Append(&file, frame);
  Append(&file, audio);
  Mp3Demuxer d;
  std::string error;
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(file), &error));
  EncodedPacket p;
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.buffer->data()[100], 42);
  EXPECT_TRUE(d.Seek(0));
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.buffer->data()[100], 42);
  EXPECT_EQ(p.pts, 0);
  file[6] = 0x80;
  Mp3Demuxer invalid;
  EXPECT_TRUE(!invalid.Open(CreateMemoryDataSource(file), &error));
}
TEST(Audio, Mp3ArtworkAndMalformedFrames) {
  for (const uint8_t version : {uint8_t{3}, uint8_t{4}}) {
    Bytes tag = {'I', 'D', '3', version, 0, 0, 0, 0, 0, 0};
    const auto picture = [&](uint8_t type, uint8_t value) {
      Bytes body = {0,   'i', 'm', 'a', 'g',  'e', '/',
                    'p', 'n', 'g', 0,   type, 0,   value};
      Four(&tag, "APIC");
      tag.insert(tag.end(), {0, 0, 0, static_cast<uint8_t>(body.size()), 0, 0});
      Append(&tag, body);
    };
    picture(4, 11);
    picture(3, 22);
    tag[9] = static_cast<uint8_t>(tag.size() - 10);
    Bytes frame(417, 0);
    frame[0] = 0xff;
    frame[1] = 0xfb;
    frame[2] = 0x90;
    Append(&tag, frame);
    std::string error;
    Mp3Demuxer d;
    EXPECT_TRUE(d.Open(CreateMemoryDataSource(tag), &error));
    EXPECT_TRUE(d.media_info().artwork != nullptr);
    EXPECT_EQ(d.media_info().artwork->at(0), 22);

    // A frame that claims bytes beyond the tag is ignored, not read from audio.
    tag[17] = 127;
    Mp3Demuxer malformed;
    EXPECT_TRUE(malformed.Open(CreateMemoryDataSource(tag), &error));
    EXPECT_TRUE(malformed.media_info().artwork == nullptr);
  }
}
TEST(Audio, Mp3GaplessEncoderDelayAndPadding) {
  Bytes frame(417, 0);
  frame[0] = 0xff;
  frame[1] = 0xfb;
  frame[2] = 0x90;
  memcpy(frame.data() + 36, "Xing", 4);
  frame[43] = 1;
  frame[47] = 100;
  memcpy(frame.data() + 48, "Lavc", 4);
  frame[69] = 0x24;
  frame[70] = 0x02;
  frame[71] = 0x58;
  Bytes audio = frame;
  memcpy(audio.data() + 36, "data", 4);
  Append(&frame, audio);
  Mp3Demuxer d;
  std::string error;
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(frame), &error));
  EXPECT_EQ(d.media_info().start_time, 1105 * int64_t(1000000) / 44100);
  EXPECT_EQ(d.media_info().duration,
            (100 * 1152 - 576 - 600) * int64_t(1000000) / 44100);
  EXPECT_TRUE(d.Seek(d.media_info().start_time));
  EncodedPacket p;
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.pts, 0);
}
TEST(Audio, Mp3VbriTableSeeksToFrameSpan) {
  Bytes frame(417, 0);
  frame[0] = 0xff;
  frame[1] = 0xfb;
  frame[2] = 0x90;
  memcpy(frame.data() + 36, "VBRI", 4);
  const auto put = [&](size_t at, uint32_t value, int width) {
    for (int i = width - 1; i >= 0; --i) {
      frame[at++] = static_cast<uint8_t>(value >> (i * 8));
    }
  };
  put(40, 1, 2);  // VBRI version.
  put(46, 40 * 417, 4);
  put(50, 40, 4);  // Forty MPEG-1 audio frames.
  put(54, 4, 2);   // Four seek entries.
  put(56, 3, 2);   // Byte scale.
  put(58, 2, 2);   // Two bytes per entry.
  put(60, 10, 2);  // Ten frames per entry.
  for (size_t at = 62; at < 70; at += 2)
    put(at, 1390, 2);
  Bytes file = frame;
  for (uint8_t i = 1; i < 40; ++i) {
    memcpy(frame.data() + 36, "data", 4);
    frame[100] = i;
    Append(&file, frame);
  }
  Mp3Demuxer d;
  std::string error;
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(file), &error));
  EXPECT_EQ(d.media_info().duration, int64_t{40} * 1152 * 1000000 / 44100);
  EXPECT_TRUE(d.Seek(700000));
  EncodedPacket packet;
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.buffer->data()[100], 20);
  EXPECT_EQ(packet.pts, int64_t{20} * 1152 * 1000000 / 44100);
  EXPECT_TRUE(d.Seek(0));
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.pts, 0);
  EXPECT_EQ(packet.buffer->data()[100], 0);
}
TEST(Audio, AdtsSparseIndexAndMalformedLength) {
  Bytes frame = {0xff, 0xf1, 0x50, 0x80, 1, 0x7f, 0xfc, 0};
  // 8-byte mono AAC-LC frame at 44.1 kHz.
  frame[3] = 0x40;
  frame[4] = 1;
  frame[5] = 0x1f;
  Bytes file;
  for (int i = 0; i < 100; ++i)
    Append(&file, frame);
  AdtsDemuxer d;
  std::string error;
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(file), &error));
  EXPECT_TRUE(d.Seek(1000000));
  EncodedPacket p;
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_TRUE(p.pts <= 1000000);
  EXPECT_TRUE(p.pts + p.duration > 1000000);
  file.pop_back();
  AdtsDemuxer invalid;
  EXPECT_TRUE(!invalid.Open(CreateMemoryDataSource(file), &error));
}
TEST(Audio, OggCrcGranuleAndRestart) {
  OggDemuxer d;
  std::string error;
  Bytes file = OpusOgg();
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(file), &error));
  EXPECT_EQ(d.media_info().duration, 20000);
  EncodedPacket p;
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.pts, 0);
  EXPECT_EQ(p.duration, 20000);
  EXPECT_TRUE(d.Seek(0));
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.pts, 0);
  file[20] ^= 1;
  OggDemuxer crc;
  EXPECT_TRUE(!crc.Open(CreateMemoryDataSource(file), &error));
  OggDemuxer overflow;
  EXPECT_TRUE(
      !overflow.Open(CreateMemoryDataSource(OpusOgg(INT64_MAX)), &error));
}
TEST(Audio, OggContinuedPacketAndMultiPacketGranuleSeek) {
  const Bytes head = {'O', 'p', 'u',  's',  'H', 'e', 'a', 'd', 1, 1,
                      0,   0,   0x80, 0xbb, 0,   0,   0,   0,   0};
  Bytes file = Page(0, 2, 0, {19}, head);
  Append(&file, Page(1, 0, 0, {8}, {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'}));
  Bytes spanning(300, 0x55);
  spanning[0] = 0xf8;  // One 20 ms Opus frame.
  spanning.back() = 0xa5;
  Append(&file, Page(2, 0, UINT64_MAX, {255},
                     Bytes(spanning.begin(), spanning.begin() + 255)));
  Bytes continued(spanning.begin() + 255, spanning.end());
  Append(&continued, {0xf8, 17, 0xf8, 18});
  Append(&file, Page(3, 1, 2880, {45, 2, 2}, continued));
  Append(&file, Page(4, 0, 3840, {2}, {0xf8, 19}));
  Append(&file, Page(5, 0, UINT64_MAX, {255},
                     Bytes(spanning.begin(), spanning.begin() + 255)));
  continued.assign(spanning.begin() + 255, spanning.end());
  Append(&continued, {0xf8, 20, 0xf8, 21});
  Append(&file, Page(6, 1, 6720, {45, 2, 2}, continued));
  Bytes tail;
  for (uint8_t marker = 22; marker < 29; ++marker)
    Append(&tail, {0xf8, marker});
  Append(&file, Page(7, 4, 13440, Bytes(7, 2), tail));
  OggDemuxer d;
  std::string error;
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(file), &error));
  EXPECT_EQ(d.media_info().duration, 280000);
  EncodedPacket packet;
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.size(), size_t{300});
  EXPECT_TRUE(memcmp(packet.buffer->data(), spanning.data(), spanning.size()) ==
              0);
  EXPECT_EQ(packet.pts, 0);
  EXPECT_EQ(packet.duration, 20000);
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.pts, 20000);
  EXPECT_EQ(packet.buffer->data()[1], 17);
  // The 100 ms preroll chooses page 6. Its first packet is incomplete
  // without page 5, so discard that fragment and anchor the other two
  // complete packets backwards from the page's granule of 140 ms.
  EXPECT_TRUE(d.Seek(240000));
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.size(), size_t{2});
  EXPECT_EQ(packet.pts, 100000);
  EXPECT_EQ(packet.buffer->data()[1], 20);
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.pts, 120000);
  EXPECT_EQ(packet.buffer->data()[1], 21);
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.pts, 140000);
  EXPECT_EQ(packet.buffer->data()[1], 22);
  EXPECT_TRUE(d.Seek(0));
  EXPECT_TRUE(d.Read(&packet) == DemuxerReadResult::kOk);
  EXPECT_EQ(packet.size(), size_t{300});
  EXPECT_EQ(packet.pts, 0);
}
Bytes FlacFrame(unsigned number) {
  Bytes frame = {0xff, 0xf8, 0x60, 0x08, static_cast<uint8_t>(number), 15};
  uint8_t crc = 0;
  for (uint8_t byte : frame) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit)
      crc = static_cast<uint8_t>((crc << 1) ^ ((crc & 0x80) ? 7 : 0));
  }
  frame.push_back(crc);
  frame.insert(frame.end(), {0, 0, 0, 0});
  return frame;
}
Bytes FlacFile() {
  Bytes info(34, 0);
  info[1] = 16;
  info[3] = 16;
  const uint64_t packed = (uint64_t(48000) << 44) | (uint64_t(15) << 36) | 48;
  for (int i = 0; i < 8; ++i)
    info[10 + i] = static_cast<uint8_t>(packed >> (56 - i * 8));
  Bytes file = {'f', 'L', 'a', 'C', 0, 0, 0, 34};
  Append(&file, info);
  file.insert(file.end(), {0x83, 0, 0, 18});
  // Sample 16 is frame 1, eleven bytes after the first frame.
  for (uint64_t value : {uint64_t(16), uint64_t(11)})
    for (int i = 7; i >= 0; --i)
      file.push_back(static_cast<uint8_t>(value >> (8 * i)));
  file.insert(file.end(), {0, 16});
  for (unsigned i = 0; i < 3; ++i)
    Append(&file, FlacFrame(i));
  return file;
}
TEST(Audio, FlacStreamInfoSeekTableAndFrameTimes) {
  FlacDemuxer d;
  std::string error;
  EXPECT_TRUE(d.Open(CreateMemoryDataSource(FlacFile()), &error));
  EXPECT_EQ(d.media_info().duration, 1000);
  EncodedPacket p;
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.pts, 0);
  EXPECT_EQ(p.duration, 333);
  EXPECT_TRUE(d.Seek(700));
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.pts, 666);
  EXPECT_TRUE(d.Seek(0));
  EXPECT_TRUE(d.Read(&p) == DemuxerReadResult::kOk);
  EXPECT_EQ(p.pts, 0);
  Bytes bad = FlacFile();
  bad[7] = 33;
  FlacDemuxer invalid;
  EXPECT_TRUE(!invalid.Open(CreateMemoryDataSource(bad), &error));
  bad = FlacFile();
  bad[8 + 10] = 0;
  bad[8 + 11] = 0;
  bad[8 + 12] = 0;
  FlacDemuxer rate;
  EXPECT_TRUE(!rate.Open(CreateMemoryDataSource(bad), &error));
  bad = FlacFile();
  bad[64 + 6] ^= 1;
  FlacDemuxer crc;
  EXPECT_TRUE(!crc.Open(CreateMemoryDataSource(bad), &error));
}
class ShortUnknownSource : public DataSource {
 public:
  explicit ShortUnknownSource(Bytes bytes) : bytes_(std::move(bytes)) {}
  int64_t Read(int64_t offset, uint8_t* out, size_t size) override {
    if (offset < 0) return -1;
    if (static_cast<uint64_t>(offset) >= bytes_.size()) return 0;
    const size_t count = std::min(
        {size, size_t(3), bytes_.size() - static_cast<size_t>(offset)});
    memcpy(out, bytes_.data() + offset, count);
    return static_cast<int64_t>(count);
  }
  int64_t size() const override { return -1; }
  bool seekable() const override { return false; }
  std::string error() const override { return {}; }

 private:
  Bytes bytes_;
};
template <class D>
void ShortUnknown(Bytes bytes, int expected) {
  D d;
  std::string error;
  EXPECT_TRUE(
      d.Open(std::make_unique<ShortUnknownSource>(std::move(bytes)), &error));
  EXPECT_TRUE(!d.media_info().seekable);
  EncodedPacket p;
  int packets = 0;
  DemuxerReadResult result;
  while ((result = d.Read(&p)) == DemuxerReadResult::kOk && packets < 100)
    ++packets;
  EXPECT_EQ(packets, expected);
  EXPECT_TRUE(result == DemuxerReadResult::kEndOfStream);
}
TEST(Audio, ShortReadsWithoutContentLengthReachEof) {
  ShortUnknown<WavDemuxer>(Wave(1, 16, 1, Bytes(200)), 1);
  ShortUnknown<FlacDemuxer>(FlacFile(), 3);
  ShortUnknown<OggDemuxer>(OpusOgg(), 1);
  Bytes adts = {0xff, 0xf1, 0x50, 0x40, 1, 0x1f, 0xfc, 0};
  ShortUnknown<AdtsDemuxer>(adts, 1);
  Bytes mp3(417, 0);
  mp3[0] = 0xff;
  mp3[1] = 0xfb;
  mp3[2] = 0x90;
  ShortUnknown<Mp3Demuxer>(mp3, 1);
}
Bytes Mp3Frame(uint8_t bitrate_byte, uint8_t mode_byte, uint8_t marker) {
  // MPEG-1 Layer III at 44.1 kHz, no CRC.
  uint8_t header[4] = {0xff, 0xfb, bitrate_byte, mode_byte};
  AdtsHeader parsed;
  if (!ParseMp3Header(header, sizeof(header), &parsed)) return {};
  Bytes frame(parsed.frame_length, 0x22);
  memcpy(frame.data(), header, sizeof(header));
  frame[16] = marker;
  return frame;
}
TEST(Audio, Mp3MidFrameLiveStreamResync) {
  // Leading mid-frame payload bytes (not ID3, not a frame sync), including a
  // stray false MP3 header (MPEG-2 22050 Hz 16 kbps) whose computed length does
  // not land on another valid frame.
  Bytes junk(180, 0x33);
  junk[0] = 0xb1;
  junk[1] = 0x00;
  junk[2] = 0x84;
  junk[3] = 0x20;
  junk[40] = 0xff;
  junk[41] = 0xf3;
  junk[42] = 0x20;
  junk[43] = 0x00;

  // 64 kbps / 44.1 kHz MPEG-1 Layer III (208 bytes, bitrate_index 5 -> 0x50),
  // alternating stereo (0x00) and joint stereo (0x40).
  Bytes stream = junk;
  for (uint8_t i = 0; i < 4; ++i) {
    Append(&stream, Mp3Frame(0x50, (i & 1) ? 0x40 : 0x00, 10 + i));
  }
  EXPECT_TRUE(Mp3Demuxer::Detect(stream.data(), stream.size()));

  // Unseekable live stream through ProbingDemuxer -> selects Mp3Demuxer,
  // skips leading junk + stray false sync, and emits all 4 frames at 44.1 kHz.
  ProbingDemuxer probed;
  std::string error;
  EXPECT_TRUE(probed.Open(std::make_unique<ShortUnknownSource>(stream),
                          "https://example.invalid/live/64k.mp3", &error));
  EXPECT_EQ(std::string(probed.name()), std::string("mp3"));
  EXPECT_TRUE(!probed.media_info().seekable);
  EXPECT_EQ(probed.media_info().streams.size(), size_t{1});
  if (!probed.media_info().streams.empty()) {
    EXPECT_EQ(probed.media_info().streams[0].audio.sample_rate, 44100);
    EXPECT_EQ(probed.media_info().streams[0].audio.channels, 2);
  }
  EncodedPacket packet;
  int64_t last_pts = -1;
  for (uint8_t i = 0; i < 4; ++i) {
    EXPECT_TRUE(probed.Read(&packet) == DemuxerReadResult::kOk);
    if (packet.buffer && packet.buffer->size() > 16) {
      EXPECT_EQ(packet.buffer->data()[16], 10 + i);
    }
    EXPECT_TRUE(packet.pts > last_pts);
    last_pts = packet.pts;
  }
  EXPECT_TRUE(probed.Read(&packet) == DemuxerReadResult::kEndOfStream);

  // High-bitrate 320 kbps / 44.1 kHz mid-frame live stream (1044-byte frames):
  // leading partial frame (900 bytes) + 3 frames requires > 3 KiB probe buffer.
  Bytes high_bitrate(900, 0x5a);
  high_bitrate[0] = 0xb1;
  for (uint8_t i = 0; i < 3; ++i) {
    Append(&high_bitrate, Mp3Frame(0xe0, 0x00, 30 + i));
  }
  ProbingDemuxer probed_320;
  EXPECT_TRUE(
      probed_320.Open(std::make_unique<ShortUnknownSource>(high_bitrate),
                      "https://example.invalid/live/320k.mp3", &error));
  EXPECT_EQ(std::string(probed_320.name()), std::string("mp3"));
  if (!probed_320.media_info().streams.empty()) {
    EXPECT_EQ(probed_320.media_info().streams[0].audio.sample_rate, 44100);
  }
  for (uint8_t i = 0; i < 3; ++i) {
    EXPECT_TRUE(probed_320.Read(&packet) == DemuxerReadResult::kOk);
    if (packet.buffer && packet.buffer->size() > 16) {
      EXPECT_EQ(packet.buffer->data()[16], 30 + i);
    }
  }
  EXPECT_TRUE(probed_320.Read(&packet) == DemuxerReadResult::kEndOfStream);
}
TEST(Audio, Mp3DetectRejectsNonMp3AndStraySync) {
  // Deterministic pseudo-random binary noise.
  Bytes noise(4096);
  uint32_t state = 0x12345678u;
  for (uint8_t& byte : noise) {
    state = state * 1664525u + 1013904223u;
    byte = static_cast<uint8_t>(state >> 24);
  }
  EXPECT_TRUE(!Mp3Demuxer::Detect(noise.data(), noise.size()));

  // Single stray 0xFF 0xFB 0x90 0x00 inside binary data.
  Bytes stray(4096, 0x11);
  stray[100] = 0xff;
  stray[101] = 0xfb;
  stray[102] = 0x90;
  stray[103] = 0x00;
  EXPECT_TRUE(!Mp3Demuxer::Detect(stray.data(), stray.size()));

  // ADTS/AAC frames must not be detected as MP3, and ProbingDemuxer picks adts.
  Bytes adts_frame = {0xff, 0xf1, 0x50, 0x40, 1, 0x1f, 0xfc, 0};
  Bytes adts;
  for (int i = 0; i < 20; ++i)
    Append(&adts, adts_frame);
  EXPECT_TRUE(!Mp3Demuxer::Detect(adts.data(), adts.size()));
  ProbingDemuxer adts_probed;
  std::string error;
  EXPECT_TRUE(
      adts_probed.Open(CreateMemoryDataSource(adts), "test.aac", &error));
  EXPECT_EQ(std::string(adts_probed.name()), std::string("adts"));

  // MPEG-TS packets (0x47 sync every 188 bytes) must not be detected as MP3.
  Bytes ts(size_t{188} * 4, 0);
  for (size_t i = 0; i < 4; ++i)
    ts[i * 188] = 0x47;
  EXPECT_TRUE(!Mp3Demuxer::Detect(ts.data(), ts.size()));

  // MP4 box header (ftyp + mdat) must not be misclassified as MP3, even when
  // mdat carries consecutive raw MP3 frames.
  Bytes mp4 = {0,   0,   0, 20, 'f', 't', 'y', 'p', 'i', 's',
               'o', 'm', 0, 0,  0,   0,   'i', 's', 'o', 'm'};
  Bytes mp3_payload;
  for (uint8_t i = 0; i < 4; ++i) {
    Append(&mp3_payload, Mp3Frame(0x50, 0x00, i));
  }
  const uint32_t mdat_size = static_cast<uint32_t>(8 + mp3_payload.size());
  mp4.insert(mp4.end(), {static_cast<uint8_t>(mdat_size >> 24),
                         static_cast<uint8_t>(mdat_size >> 16),
                         static_cast<uint8_t>(mdat_size >> 8),
                         static_cast<uint8_t>(mdat_size), 'm', 'd', 'a', 't'});
  Append(&mp4, mp3_payload);
  ProbingDemuxer mp4_probed;
  // Opening fails because there is no moov box, but it must be Mp4Demuxer's
  // error, never misclassified as Mp3Demuxer.
  EXPECT_TRUE(
      !mp4_probed.Open(CreateMemoryDataSource(mp4), "test.mp4", &error));
  EXPECT_EQ(std::string(mp4_probed.name()), std::string("mp4"));
}
TEST(Audio, PcmConvertsIntegerAndRejectsNonfiniteFloat) {
  AudioConfig config = {AudioCodec::kPCM, "pcm_s24le", 48000, 1, {24, 0, 0}};
  PcmAudioDecoder d;
  std::string error;
  EXPECT_TRUE(d.Initialize(config, {48000, 2}, &error));
  EncodedPacket p;
  p.pts = 123;
  p.buffer = PacketBuffer::Copy(Bytes{0, 0, 0x80, 0xff, 0xff, 0x7f}.data(), 6);
  std::shared_ptr<AudioBuffer> output;
  EXPECT_TRUE(d.Decode(p, [&](auto b) { output = std::move(b); }));
  EXPECT_TRUE(output);
  EXPECT_EQ(output->pts, 123);
  EXPECT_EQ(output->frames(), 2);
  EXPECT_EQ(output->samples[0], -1.0f);
  EXPECT_TRUE(output->samples[2] > 0.99f);
  config.extradata = {32, 1, 0};
  PcmAudioDecoder f;
  EXPECT_TRUE(f.Initialize(config, {48000, 1}, &error));
  const uint32_t nan = 0x7fc00000;
  p.buffer = PacketBuffer::Copy(reinterpret_cast<const uint8_t*>(&nan), 4);
  EXPECT_TRUE(f.Decode(p, [&](auto b) { output = std::move(b); }));
  EXPECT_EQ(output->samples[0], 0.0f);
}
}  // namespace
}  // namespace lychee
// NOLINTEND(bugprone-throwing-static-initialization)
