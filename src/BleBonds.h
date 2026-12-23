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

inline bool parseAddrText(const char *s, uint8_t out[6]) {
  if (!s) return false;
  uint8_t v[6];
  for (int i = 0; i < 6; i++) {
    int byte = 0;
    for (int k = 0; k < 2; k++) {
      char c = *s++;
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) return false;
      byte = byte * 16 + d;
    }
    v[5 - i] = (uint8_t)byte;
    if (*s++ != (i < 5 ? ':' : '\0')) return false;
  }
  memcpy(out, v, 6);
  return true;
}

template <typename T, int N>
class Ring {
 public:
  void push(const T &v) {
    if (count_ == N) {
      lost_++;
      head_ = (head_ + 1) % N;
      count_--;
    }
    items_[(head_ + count_) % N] = v;
    count_++;
  }
  bool pop(T &out) {
    if (!count_) return false;
    out = items_[head_];
    head_ = (head_ + 1) % N;
    count_--;
    return true;
  }
  unsigned takeLost() {
    unsigned n = lost_;
    lost_ = 0;
    return n;
  }

 private:
  T items_[N];
  int head_ = 0, count_ = 0;
  unsigned lost_ = 0;
};

}  // namespace blebonds
