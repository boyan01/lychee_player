#ifndef LYCHEE_API_C_API_INTERNAL_H_
#define LYCHEE_API_C_API_INTERNAL_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "pipeline/player/player.h"

struct lychee_player {
  // Not a unique_ptr: its reset() clears the pointer before ~Player joins
  // the threads, and an event callback may still call into the player
  // until then.
  lychee::Player* player = nullptr;
  ~lychee_player() { delete player; }
};

namespace lychee::api {

// Copies |result| into a caller's struct, no more than its struct_size, and
// leaves that size as it was: a caller reusing the struct must not have the
// next call write past it.
template <typename T>
void CopyOut(const T& result, T* out) {
  const uint32_t size = out->struct_size;
  std::memcpy(out, &result, std::min<size_t>(size, sizeof(result)));
  out->struct_size = size;
}

}  // namespace lychee::api

#endif  // LYCHEE_API_C_API_INTERNAL_H_
