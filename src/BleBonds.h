#pragma once

#include <cstdint>
#include <cstring>

namespace blebonds {

inline bool sameAddr(const uint8_t a[6], const uint8_t b[6]) { return memcmp(a, b, 6) == 0; }

inline int bondToDelete(const uint8_t (*peers)[6], int count, const uint8_t* scale,
                        const uint8_t* incoming) {
  for (int i = 0; i < count; i++) {
    if (scale && sameAddr(peers[i], scale)) continue;
    if (incoming && sameAddr(peers[i], incoming)) continue;
    return i;
  }
  return -1;
}

}  // namespace blebonds
