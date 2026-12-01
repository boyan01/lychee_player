#ifndef LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_FRAGMENTS_H_
#define LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_FRAGMENTS_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "backends/demuxers/mp4/mp4_types.h"
#include "media/demuxer.h"

namespace lychee {

namespace mp4 {

// Owns all fragmented MP4 index/scan state (moof/mfra/sidx) when a moov box
// contains mvex. Non-fragmented files allocate none of this state.
class FragmentState {
 public:
  FragmentState(int64_t fragment_duration, int64_t first_fragment_offset);

  bool Open(const IoContext& io,
            MediaInfo* media_info,
            std::vector<Track>* tracks,
            std::string* error);
  LoadResult Fill(const IoContext& io, std::vector<Track>* tracks);
  bool Seek(const IoContext& io, std::vector<Track>* tracks, int64_t time);

 private:
  struct SeekPoint {
    int64_t time;
    int64_t offset;
  };
  struct MoofSummary {
    int64_t start = kNoTimestamp;
    int64_t sync_time = kNoTimestamp;
    int64_t end = kNoTimestamp;
    size_t samples = 0;
    bool relative = false;
  };

  LoadResult ReadMoof(const IoContext& io,
                      int64_t offset,
                      uint64_t size,
                      std::vector<uint8_t>* moof);
  bool ParseMoof(const IoContext& io,
                 const uint8_t* data,
                 size_t size,
                 int64_t offset,
                 bool store,
                 std::vector<Track>* tracks,
                 std::vector<int64_t>* decode_times,
                 MoofSummary* summary);
  LoadResult LoadNextFragment(const IoContext& io, std::vector<Track>* tracks);
  std::vector<int64_t> DecodeTimesAt(const std::vector<Track>& tracks,
                                     int64_t time) const;
  LoadResult StartAt(const IoContext& io,
                     std::vector<Track>* tracks,
                     int64_t offset,
                     int64_t time);
  bool ReadMfra(const IoContext& io, const std::vector<Track>& tracks);
  void ReadSidx(const IoContext& io, const std::vector<Track>& tracks);
  bool ReadLastFragments(const IoContext& io, std::vector<Track>* tracks);
  LoadResult Scan(const IoContext& io,
                  std::vector<Track>* tracks,
                  int64_t* offset,
                  std::vector<int64_t>* decode_times,
                  int64_t until,
                  bool add_points);
  LoadResult ScanIndex(const IoContext& io,
                       std::vector<Track>* tracks,
                       int64_t time);

  int64_t fragment_duration_ = kNoTimestamp;
  int64_t first_fragment_offset_ = 0;
  int64_t next_fragment_offset_ = 0;
  bool fragments_ended_ = false;
  int64_t last_fragment_start_ = kNoTimestamp;
  int seek_track_ = 0;
  std::vector<SeekPoint> seek_points_;
  bool index_complete_ = false;
  int64_t scan_offset_ = 0;
  std::vector<int64_t> scan_decode_times_;
  int64_t fragment_end_ = kNoTimestamp;
  size_t scanned_samples_ = 0;
};

}  // namespace mp4

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_FRAGMENTS_H_
