#include "backends/demuxers/hls/hls_playlist.h"

#include <algorithm>
#include <cctype>
#include <map>

#include "base/time.h"
#include "base/url.h"
#include "media/data_source.h"

namespace lychee {

namespace {

// A playlist with more is not one this player can hold: a day of 1 s
// segments is 86400.
constexpr size_t kMaxSegments = 200000;
// Durations are clamped to this many seconds (194 days), so that the
// microseconds of kMaxSegments of them add up without overflow.
constexpr int64_t kMaxSeconds = int64_t{1} << 24;
// Bytes of the URLs segments keep (their own, their key's and their
// map's), at most. Each segment has a copy, so a long key URI, or a long
// URL relative ones resolve against, adds up over many short entries;
// 40000 segments with links of 1 KB come to 40 MB.
constexpr size_t kMaxUrlBytes = size_t{128} << 20;
// Variants kept from a master playlist; real ones list tens.
constexpr size_t kMaxVariants = 256;

bool StartsWith(const std::string& text, const char* prefix) {
  return text.compare(0, std::char_traits<char>::length(prefix), prefix) == 0;
}

std::string Trim(const std::string& text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return text.substr(begin, end - begin);
}

// A decimal-integer, without locale dependence or overflow (clamped).
int64_t ParseInteger(const std::string& text, size_t* used = nullptr) {
  int64_t value = 0;
  size_t i = 0;
  while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
    if (value < (int64_t{1} << 50)) {
      value = value * 10 + (text[i] - '0');
    }
    ++i;
  }
  if (used) {
    *used = i;
  }
  return value;
}

// A decimal-floating-point number of seconds (EXTINF) in microseconds.
// Written out: strtod follows the locale's decimal separator.
int64_t ParseSeconds(const std::string& text) {
  size_t used = 0;
  int64_t micros =
      std::min(ParseInteger(text, &used), kMaxSeconds) * kMicrosPerSecond;
  if (used < text.size() && text[used] == '.') {
    int64_t scale = kMicrosPerSecond / 10;
    for (size_t i = used + 1;
         i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]));
         ++i) {
      micros += (text[i] - '0') * scale;
      scale /= 10;
    }
  }
  return micros;
}

// An attribute list (RFC 8216 4.2): NAME=VALUE pairs, values quoted or
// not.
std::map<std::string, std::string> ParseAttributes(const std::string& text) {
  std::map<std::string, std::string> attributes;
  size_t i = 0;
  while (i < text.size()) {
    size_t equals = text.find('=', i);
    if (equals == std::string::npos) {
      break;
    }
    std::string name = Trim(text.substr(i, equals - i));
    std::string value;
    i = equals + 1;
    if (i < text.size() && text[i] == '"') {
      size_t close = text.find('"', i + 1);
      if (close == std::string::npos) {
        close = text.size();
      }
      value = text.substr(i + 1, close - i - 1);
      i = text.find(',', close);
    } else {
      size_t comma = text.find(',', i);
      value = Trim(text.substr(
          i, comma == std::string::npos ? std::string::npos : comma - i));
      i = comma;
    }
    attributes[name] = value;
    if (i == std::string::npos) {
      break;
    }
    ++i;
  }
  return attributes;
}

int HexDigit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// A hexadecimal-sequence (0x...) of up to 128 bits, right-aligned in |iv|.
bool ParseIv(const std::string& text, uint8_t iv[16]) {
  if (text.size() < 3 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X') ||
      text.size() - 2 > 32) {
    return false;
  }
  std::fill(iv, iv + 16, uint8_t{0});
  int nibble = 0;
  for (size_t i = text.size(); i-- > 2; ++nibble) {
    const int digit = HexDigit(text[i]);
    if (digit < 0) {
      return false;
    }
    iv[15 - nibble / 2] |= static_cast<uint8_t>(digit << (nibble % 2 * 4));
  }
  return true;
}

SegmentKey ParseKey(const std::string& text, const std::string& base_url) {
  auto attributes = ParseAttributes(text);
  SegmentKey key;
  const std::string& method = attributes["METHOD"];
  if (method == "NONE") {
    return key;
  }
  key.method = method == "AES-128" ? SegmentKey::Method::kAes128
                                   : SegmentKey::Method::kOther;
  key.url = ResolveUrl(base_url, attributes["URI"]);
  auto iv = attributes.find("IV");
  if (iv != attributes.end()) {
    key.has_iv = ParseIv(iv->second, key.iv);
    if (!key.has_iv) {
      key.method = SegmentKey::Method::kOther;  // Not one that can be used.
    }
  }
  return key;
}

}  // namespace

bool ParseHlsPlaylist(const std::string& text,
                      const std::string& base_url,
                      MediaPlaylist* playlist,
                      std::string* error) {
  *playlist = MediaPlaylist();
  bool first = true;
  bool pending_variant = false;
  MediaVariant variant;
  int64_t duration = -1;
  int64_t range_length = -1;
  int64_t range_offset = -1;
  int64_t discontinuity_base = 0;
  int64_t discontinuities = 0;
  SegmentKey key;
  bool initialization = false;
  SegmentMap map;
  size_t url_bytes = 0;
  // A URL the playlist may not make the player open fails all of it.
  auto refused = [&](const std::string& url) {
    if (url.empty() || MayOpenReference(base_url, url)) {
      return false;
    }
    *error = "HLS playlist refers to a URL it may not open: " + url;
    return true;
  };
  size_t i = 0;
  while (i < text.size()) {
    size_t newline = text.find('\n', i);
    if (newline == std::string::npos) {
      newline = text.size();
    }
    std::string line = Trim(text.substr(i, newline - i));
    i = newline + 1;
    if (first) {
      if (StartsWith(line, "\xEF\xBB\xBF")) {
        line = line.substr(3);
      }
      if (!StartsWith(line, "#EXTM3U")) {
        *error = "not an HLS playlist";
        return false;
      }
      first = false;
      continue;
    }
    if (line.empty()) {
      continue;
    }
    if (StartsWith(line, "#EXT-X-STREAM-INF:")) {
      auto attributes = ParseAttributes(line.substr(18));
      variant = MediaVariant();
      variant.bandwidth = ParseInteger(attributes["BANDWIDTH"]);
      variant.codecs = attributes["CODECS"];
      variant.audio = attributes["AUDIO"];
      variant.subtitles = attributes["SUBTITLES"];
      const std::string& resolution = attributes["RESOLUTION"];
      size_t x = resolution.find('x');
      if (x != std::string::npos) {
        variant.width = static_cast<int>(ParseInteger(resolution.substr(0, x)));
        variant.height =
            static_cast<int>(ParseInteger(resolution.substr(x + 1)));
      }
      // A decimal-floating-point, read as ParseSeconds() reads seconds.
      variant.frame_rate =
          static_cast<double>(ParseSeconds(attributes["FRAME-RATE"])) /
          kMicrosPerSecond;
      pending_variant = true;
      playlist->master = true;
    } else if (StartsWith(line, "#EXT-X-MEDIA:")) {
      auto attributes = ParseAttributes(line.substr(13));
      MediaRendition rendition;
      const std::string& type = attributes["TYPE"];
      rendition.type = type == "AUDIO"       ? MediaRendition::Type::kAudio
                       : type == "VIDEO"     ? MediaRendition::Type::kVideo
                       : type == "SUBTITLES" ? MediaRendition::Type::kSubtitles
                                             : MediaRendition::Type::kOther;
      rendition.group = attributes["GROUP-ID"];
      rendition.name = attributes["NAME"];
      rendition.language = attributes["LANGUAGE"];
      rendition.is_default = attributes["DEFAULT"] == "YES";
      rendition.forced = attributes["FORCED"] == "YES";
      rendition.role =
          TrackRoleFromCharacteristics(attributes["CHARACTERISTICS"]);
      auto uri = attributes.find("URI");
      if (uri != attributes.end()) {
        rendition.url = ResolveUrl(base_url, uri->second);
        if (refused(rendition.url)) {
          return false;
        }
      }
      playlist->renditions.push_back(std::move(rendition));
      playlist->master = true;
    } else if (StartsWith(line, "#EXTINF:")) {
      duration = ParseSeconds(line.substr(8));
    } else if (StartsWith(line, "#EXT-X-TARGETDURATION:")) {
      playlist->target_duration =
          std::min(ParseInteger(line.substr(22)), kMaxSeconds) *
          kMicrosPerSecond;
    } else if (StartsWith(line, "#EXT-X-MEDIA-SEQUENCE:")) {
      playlist->media_sequence = ParseInteger(line.substr(22));
    } else if (StartsWith(line, "#EXT-X-DISCONTINUITY-SEQUENCE:")) {
      discontinuity_base = ParseInteger(line.substr(30));
    } else if (line == "#EXT-X-DISCONTINUITY") {
      ++discontinuities;
    } else if (line == "#EXT-X-ENDLIST" || line == "#EXT-X-PLAYLIST-TYPE:VOD") {
      // A VOD playlist cannot change, ENDLIST or not.
      playlist->ended = true;
    } else if (line == "#EXT-X-PLAYLIST-TYPE:EVENT") {
      playlist->event = true;
    } else if (StartsWith(line, "#EXT-X-BYTERANGE:")) {
      std::string range = line.substr(17);
      size_t at = range.find('@');
      range_length = ParseInteger(range);
      range_offset =
          at == std::string::npos ? -1 : ParseInteger(range.substr(at + 1));
    } else if (StartsWith(line, "#EXT-X-KEY:")) {
      key = ParseKey(line.substr(11), base_url);
      // Only AES-128 keys are fetched (SAMPLE-AES ones are skd:// and the
      // like, for a DRM system).
      if (key.method == SegmentKey::Method::kAes128 && refused(key.url)) {
        return false;
      }
    } else if (StartsWith(line, "#EXT-X-MAP:")) {
      auto attributes = ParseAttributes(line.substr(11));
      initialization = true;
      map = SegmentMap();
      map.url = ResolveUrl(base_url, attributes["URI"]);
      if (refused(map.url)) {
        return false;
      }
      map.key = key;
      auto range = attributes.find("BYTERANGE");
      if (range != attributes.end()) {
        const size_t at = range->second.find('@');
        map.length = ParseInteger(range->second);
        map.offset = at == std::string::npos
                         ? 0
                         : ParseInteger(range->second.substr(at + 1));
      }
    } else if (line[0] == '#') {
      continue;  // Comments and tags this player does not use.
    } else if (pending_variant) {
      variant.url = ResolveUrl(base_url, line);
      if (refused(variant.url)) {
        return false;
      }
      if (playlist->variants.size() < kMaxVariants) {
        playlist->variants.push_back(variant);
      }
      pending_variant = false;
    } else {
      if (playlist->segments.size() >= kMaxSegments) {
        *error = "HLS playlist with too many segments";
        return false;
      }
      MediaSegment segment;
      segment.url = ResolveUrl(base_url, line);
      if (refused(segment.url)) {
        return false;
      }
      segment.duration = std::max<int64_t>(duration, 0);
      segment.sequence = playlist->media_sequence +
                         static_cast<int64_t>(playlist->segments.size());
      segment.discontinuity = discontinuity_base + discontinuities;
      segment.key = key;
      segment.initialization = initialization;
      segment.map = map;
      url_bytes += segment.url.size() + key.url.size() +
                   (initialization ? map.url.size() + map.key.url.size() : 0);
      if (url_bytes > kMaxUrlBytes) {
        *error = "HLS playlist with too many bytes of URLs";
        return false;
      }
      if (range_length >= 0) {
        segment.length = range_length;
        segment.offset = range_offset;
        if (segment.offset < 0) {
          // Right after the previous range of the same resource.
          const MediaSegment* previous =
              playlist->segments.empty() ? nullptr : &playlist->segments.back();
          segment.offset =
              previous && previous->url == segment.url && previous->length >= 0
                  ? previous->offset + previous->length
                  : 0;
        }
      }
      playlist->segments.push_back(segment);
      duration = -1;
      range_length = range_offset = -1;
    }
  }
  if (first) {
    *error = "empty HLS playlist";
    return false;
  }
  return true;
}

}  // namespace lychee
