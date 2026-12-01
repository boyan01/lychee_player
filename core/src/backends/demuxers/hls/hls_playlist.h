#ifndef LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_PLAYLIST_H_
#define LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_PLAYLIST_H_

#include <string>

#include "backends/demuxers/segmented/segmented_playlist.h"

namespace lychee {

// Parses |text|, resolving URLs against |base_url| (the playlist's URL
// after redirects). False with |error| set if it is not a playlist.
bool ParseHlsPlaylist(const std::string& text,
                      const std::string& base_url,
                      MediaPlaylist* playlist,
                      std::string* error);

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_PLAYLIST_H_
