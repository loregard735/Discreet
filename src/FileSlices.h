#pragma once
#include <cstddef>
#include <cstdint>

namespace comm {

// Copies size bytes through buf in slices of at most cap bytes.
// read(off, buf, want) returns the bytes read; write(buf, n) returns false to stop.
template <typename Read, typename Write>
bool copySlices(size_t size, uint8_t *buf, size_t cap, Read read, Write write) {
  for (size_t off = 0; off < size;) {
    size_t want = size - off < cap ? size - off : cap;
    size_t got = read(off, buf, want);
    if (got == 0 || got > want || !write(buf, got)) return false;
    off += got;
  }
  return true;
}

}  // namespace comm
