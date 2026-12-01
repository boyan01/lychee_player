#ifndef LYCHEE_MEDIA_SUBTITLE_DECODER_H_
#define LYCHEE_MEDIA_SUBTITLE_DECODER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "media/encoded_packet.h"
#include "media/stream_info.h"

namespace lychee {

// A subtitle picture: premultiplied RGBA rows of |width| * 4 bytes, at
// (x, y) on the canvas it belongs to.
struct SubtitleBitmap {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
  bool operator==(const SubtitleBitmap&) const = default;
};

// A timed piece of plain text or, for bitmap subtitles (PGS, DVB, VobSub),
// pictures, on the media timeline.
struct SubtitleCue {
  int64_t start = kNoTimestamp;
  // kNoTimestamp: until the next cue starts.
  int64_t end = kNoTimestamp;
  std::string text;
  // Bitmap subtitles: the canvas the pictures are placed on, the size the
  // stream was authored for (0 if it does not say: the video's).
  int canvas_width = 0;
  int canvas_height = 0;
  std::shared_ptr<const std::vector<SubtitleBitmap>> bitmaps;
};

// Internal, bounded cue packets from shared demuxers. Their pixel bytes count
// towards the existing packet budgets; pts/duration remain in EncodedPacket so
// HLS offsets and seamless loops use the same timestamp path as other codecs.
std::shared_ptr<PacketBuffer> PackSubtitleCue(const SubtitleCue& cue);
bool UnpackSubtitleCue(const EncodedPacket& packet, SubtitleCue* cue);

// Decodes subtitle packets into cues.
class SubtitleDecoder {
 public:
  virtual ~SubtitleDecoder() = default;

  virtual const char* name() const = 0;
  virtual bool Initialize(const SubtitleConfig& config, std::string* error) = 0;
  // Appends the packet's cues to |cues|. Returns false on fatal errors.
  virtual bool Decode(const EncodedPacket& packet,
                      std::vector<SubtitleCue>* cues) = 0;
  virtual void Flush() = 0;
};

// The plain text of an ASS/SSA event: |line| is a Dialogue line ("Dialogue:
// Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text") or the
// same fields after Start and End, prefixed by ReadOrder, as in Matroska and
// FFmpeg's decoded rects. Override blocks ({...}) are dropped, \N and \n
// become line breaks, \h a space.
inline std::string AssToPlainText(std::string_view line) {
  constexpr std::string_view kDialogue = "Dialogue:";
  int fields_before_text = 8;
  if (line.substr(0, kDialogue.size()) == kDialogue) {
    line.remove_prefix(kDialogue.size());
    fields_before_text = 9;
  }
  for (int i = 0; i < fields_before_text; ++i) {
    size_t comma = line.find(',');
    if (comma == std::string_view::npos) {
      return std::string();
    }
    line.remove_prefix(comma + 1);
  }
  std::string text;
  bool in_override = false;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (in_override) {
      in_override = c != '}';
    } else if (c == '{') {
      in_override = true;
    } else if (c == '\\' && i + 1 < line.size() &&
               (line[i + 1] == 'N' || line[i + 1] == 'n')) {
      text += '\n';
      ++i;
    } else if (c == '\\' && i + 1 < line.size() && line[i + 1] == 'h') {
      text += ' ';
      ++i;
    } else if (c != '\r') {
      text += c;
    }
  }
  // Trailing line breaks would add empty lines under the cue.
  while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) {
    text.pop_back();
  }
  return text;
}

// The cues of a whole subtitle file (lychee_player_add_subtitle()):
// SubRip, WebVTT or ASS/SSA, told apart by their content rather than the
// file name, as plain text the way TextSubtitleDecoder gives the same
// codecs in a container. A byte order mark says UTF-8 or UTF-16; without
// one the text is in |encoding| (an IANA name, ConvertToUtf8()) or, if
// empty, UTF-8 when it is valid UTF-8 and else the legacy encoding it
// looks like: GB18030, Big5 or windows-1252. Cue times count from the
// file's zero. |format| gets the codec name ("subrip", "webvtt", "ass").
// False if the data is none of them, or has no cue.
bool ParseSubtitleFile(std::string_view data,
                       const std::string& encoding,
                       std::vector<SubtitleCue>* cues,
                       std::string* format);

}  // namespace lychee

#endif  // LYCHEE_MEDIA_SUBTITLE_DECODER_H_
