#ifndef LYCHEE_BACKENDS_DEMUXERS_MATROSKA_EBML_H_
#define LYCHEE_BACKENDS_DEMUXERS_MATROSKA_EBML_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "media/stream_info.h"

namespace lychee {

namespace ebml {

// Element IDs (RFC 9559), with their marker bits.
inline constexpr uint32_t kEbml = 0x1A45DFA3;
inline constexpr uint32_t kDocType = 0x4282;
inline constexpr uint32_t kSegment = 0x18538067;
inline constexpr uint32_t kSeekHead = 0x114D9B74;
inline constexpr uint32_t kSeek = 0x4DBB;
inline constexpr uint32_t kSeekId = 0x53AB;
inline constexpr uint32_t kSeekPosition = 0x53AC;
inline constexpr uint32_t kInfo = 0x1549A966;
inline constexpr uint32_t kTimestampScale = 0x2AD7B1;
inline constexpr uint32_t kDuration = 0x4489;
inline constexpr uint32_t kTitle = 0x7BA9;
inline constexpr uint32_t kTracks = 0x1654AE6B;
inline constexpr uint32_t kTrackEntry = 0xAE;
inline constexpr uint32_t kTrackNumber = 0xD7;
inline constexpr uint32_t kTrackType = 0x83;
inline constexpr uint32_t kFlagDefault = 0x88;
inline constexpr uint32_t kFlagForced = 0x55AA;
inline constexpr uint32_t kFlagHearingImpaired = 0x55AB;
inline constexpr uint32_t kFlagVisualImpaired = 0x55AC;
inline constexpr uint32_t kFlagTextDescriptions = 0x55AD;
inline constexpr uint32_t kFlagCommentary = 0x55AF;
inline constexpr uint32_t kTrackUid = 0x73C5;
inline constexpr uint32_t kDefaultDuration = 0x23E383;
inline constexpr uint32_t kName = 0x536E;
inline constexpr uint32_t kLanguage = 0x22B59C;
inline constexpr uint32_t kLanguageBcp47 = 0x22B59D;
inline constexpr uint32_t kCodecId = 0x86;
inline constexpr uint32_t kCodecPrivate = 0x63A2;
inline constexpr uint32_t kCodecDelay = 0x56AA;
inline constexpr uint32_t kVideo = 0xE0;
inline constexpr uint32_t kPixelWidth = 0xB0;
inline constexpr uint32_t kPixelHeight = 0xBA;
inline constexpr uint32_t kDisplayWidth = 0x54B0;
inline constexpr uint32_t kDisplayHeight = 0x54BA;
inline constexpr uint32_t kDisplayUnit = 0x54B2;
inline constexpr uint32_t kColour = 0x55B0;
inline constexpr uint32_t kMatrixCoefficients = 0x55B1;
inline constexpr uint32_t kRange = 0x55B9;
inline constexpr uint32_t kTransferCharacteristics = 0x55BA;
inline constexpr uint32_t kPrimaries = 0x55BB;
inline constexpr uint32_t kProjection = 0x7670;
inline constexpr uint32_t kProjectionType = 0x7671;
inline constexpr uint32_t kProjectionPoseRoll = 0x7675;
inline constexpr uint32_t kAudio = 0xE1;
inline constexpr uint32_t kSamplingFrequency = 0xB5;
inline constexpr uint32_t kOutputSamplingFrequency = 0x78B5;
inline constexpr uint32_t kChannels = 0x9F;
inline constexpr uint32_t kContentEncodings = 0x6D80;
inline constexpr uint32_t kContentEncoding = 0x6240;
inline constexpr uint32_t kContentEncodingType = 0x5033;
inline constexpr uint32_t kContentCompression = 0x5034;
inline constexpr uint32_t kContentCompAlgo = 0x4254;
inline constexpr uint32_t kContentCompSettings = 0x4255;
inline constexpr uint32_t kCluster = 0x1F43B675;
inline constexpr uint32_t kTimestamp = 0xE7;
inline constexpr uint32_t kSimpleBlock = 0xA3;
inline constexpr uint32_t kBlockGroup = 0xA0;
inline constexpr uint32_t kBlock = 0xA1;
inline constexpr uint32_t kBlockDuration = 0x9B;
inline constexpr uint32_t kDiscardPadding = 0x75A2;
inline constexpr uint32_t kReferenceBlock = 0xFB;
inline constexpr uint32_t kCues = 0x1C53BB6B;
inline constexpr uint32_t kCuePoint = 0xBB;
inline constexpr uint32_t kCueTime = 0xB3;
inline constexpr uint32_t kCueTrackPositions = 0xB7;
inline constexpr uint32_t kCueTrack = 0xF7;
inline constexpr uint32_t kCueClusterPosition = 0xF1;
inline constexpr uint32_t kTags = 0x1254C367;
inline constexpr uint32_t kTag = 0x7373;
inline constexpr uint32_t kTargets = 0x63C0;
inline constexpr uint32_t kTagTrackUid = 0x63C5;
inline constexpr uint32_t kTagEditionUid = 0x63C9;
inline constexpr uint32_t kTagChapterUid = 0x63C4;
inline constexpr uint32_t kTagAttachmentUid = 0x63C6;
inline constexpr uint32_t kSimpleTag = 0x67C8;
inline constexpr uint32_t kTagName = 0x45A3;
inline constexpr uint32_t kTagString = 0x4487;
inline constexpr uint32_t kAttachments = 0x1941A469;
inline constexpr uint32_t kAttachedFile = 0x61A7;
inline constexpr uint32_t kFileName = 0x466E;
inline constexpr uint32_t kFileMediaType = 0x4660;
inline constexpr uint32_t kFileData = 0x465C;
inline constexpr uint32_t kChapters = 0x1043A770;

// An element inside a master element body already in memory.
struct Child {
  uint32_t id = 0;
  const uint8_t* data = nullptr;
  size_t size = 0;
};

// Reads an EBML variable-length integer at |data[*pos]|. IDs keep their
// marker bits (max 4 bytes). Sizes with all value bits 1 set |*unknown|.
bool ReadVint(const uint8_t* data,
              size_t size,
              size_t* pos,
              bool id,
              uint64_t* value,
              bool* unknown = nullptr,
              int* length = nullptr);

// Splits a master element body into child elements, stopping at the first
// malformed child.
std::vector<Child> Children(const uint8_t* data, size_t size);

uint64_t UInt(const Child& child);
int64_t SignedInt(const Child& child);
double Float(const Child& child);
std::string String(const Child& child);
std::vector<uint8_t> Binary(const Child& child);

bool IsTopLevel(uint32_t id);

// Codec ID and AudioSpecificConfig synthesis for legacy Matroska codecs.
std::vector<uint8_t> AacConfig(const std::string& codec_id,
                               int sample_rate,
                               int channels);
void MapVideoCodec(const std::string& id, VideoConfig* config);
void MapAudioCodec(const std::string& id, AudioConfig* config);
void MapSubtitleCodec(const std::string& id, SubtitleConfig* config);

// Unpacks frame sizes from a Matroska Block/SimpleBlock lacing header at
// |data[*pos]|, advancing |*pos| to the first frame payload. Returns false if
// malformed.
bool ParseBlockLacing(const uint8_t* data,
                      size_t size,
                      size_t* pos,
                      int lacing,
                      uint64_t track_number,
                      std::vector<size_t>* sizes);

}  // namespace ebml

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_MATROSKA_EBML_H_
