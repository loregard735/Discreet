#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace bleproto {

constexpr size_t kHeaderLen = 4;
constexpr size_t kMaxRequest = 49152;
constexpr uint32_t kChunkTimeoutMs = 5000;
constexpr uint16_t kMaxIndex = 0x7FFF;

struct FrameHeader {
  uint16_t id;
  uint16_t index;
  bool last;
};

inline bool readHeader(const uint8_t *p, size_t n, FrameHeader &h) {
  if (!p || n < kHeaderLen) return false;
  uint16_t seq = (uint16_t)(p[2] | p[3] << 8);
  h.id = (uint16_t)(p[0] | p[1] << 8);
  h.index = seq & kMaxIndex;
  h.last = (seq & 0x8000) != 0;
  return true;
}

inline void writeHeader(uint8_t out[4], const FrameHeader &h) {
  uint16_t seq = (uint16_t)((h.index & kMaxIndex) | (h.last ? 0x8000 : 0));
  out[0] = (uint8_t)(h.id & 0xFF);
  out[1] = (uint8_t)(h.id >> 8);
  out[2] = (uint8_t)(seq & 0xFF);
  out[3] = (uint8_t)(seq >> 8);
}

constexpr size_t kMinRequestCapacity = 512;

inline size_t grownCapacity(size_t capacity, size_t need) {
  size_t c = capacity < kMinRequestCapacity ? kMinRequestCapacity : capacity;
  while (c < need && c < kMaxRequest) c *= 2;
  return c < kMaxRequest ? c : kMaxRequest;
}

class Reassembler {
 public:
  enum Result { MORE, DONE, ERROR };

  Result add(const uint8_t *data, size_t len, uint32_t nowMs) {
    failed_ = false;
    if (done_) { done_ = false; text_.clear(); }
    FrameHeader h;
    if (!readHeader(data, len, h)) {
      if (active_) fail(id_);
      return ERROR;
    }
    if (active_ && nowMs - lastMs_ >= kChunkTimeoutMs) fail(id_);
    if (active_ && h.id != id_) fail(id_);
    if (!active_) {
      if (h.index != 0) {
        if (muted_ && h.id == mutedId_) return ERROR;
        if (!failed_) fail(h.id);
        return ERROR;
      }
      if (h.id == mutedId_) muted_ = false;
      active_ = true;
      id_ = h.id;
      next_ = 0;
    }
    if (h.index != next_) { fail(h.id); return ERROR; }
    size_t n = len - kHeaderLen;
    if (text_.size() + n > kMaxRequest) { fail(h.id); return ERROR; }
    if (text_.capacity() < text_.size() + n) grow(text_.size() + n);
    text_.append((const char *)data + kHeaderLen, n);
    lastMs_ = nowMs;
    if (h.last) {
      active_ = false;
      done_ = true;
      return DONE;
    }
    next_++;
    return MORE;
  }

  bool poll(uint32_t nowMs) {
    if (!active_ || nowMs - lastMs_ < kChunkTimeoutMs) return false;
    failed_ = false;
    fail(id_);
    return true;
  }

  const std::string &text() const { return text_; }
  std::string take() {
    std::string out;
    out.swap(text_);
    done_ = false;
    return out;
  }
  uint16_t id() const { return id_; }
  bool failed() const { return failed_; }
  uint16_t failedId() const { return failedId_; }
  void reset() {
    text_.clear();
    text_.shrink_to_fit();
    active_ = done_ = failed_ = false;
  }
  // Already answered: the rest of this request's frames fail without a new failed().
  void abandon(uint16_t id) {
    reset();
    muted_ = true;
    mutedId_ = id;
  }

 private:
  // reserve() on a non-empty string may round up to twice the old capacity, past the cap.
  void grow(size_t need) {
    std::string t;
    t.reserve(grownCapacity(text_.capacity(), need));
    t.append(text_);
    text_.swap(t);
  }

  void fail(uint16_t id) {
    failed_ = true;
    failedId_ = id;
    muted_ = true;
    mutedId_ = id;
    active_ = false;
    std::string().swap(text_);
  }

  std::string text_;
  bool active_ = false, done_ = false, failed_ = false, muted_ = false;
  uint16_t id_ = 0, failedId_ = 0, mutedId_ = 0, next_ = 0;
  uint32_t lastMs_ = 0;
};

namespace detail {
inline void appendLine(std::string &out, const std::string &s) {
  for (char c : s)
    if (c != '\n' && c != '\r') out += c;
}
inline bool isCors(const std::string &name) {
  static const char p[] = "access-control-";
  if (name.size() < sizeof(p) - 1) return false;
  for (size_t i = 0; i < sizeof(p) - 1; i++)
    if ((name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]) != p[i]) return false;
  return true;
}
}

// "<status> <type>\n", one "<Name>: <value>\n" per header (CORS left out), then a blank line.
inline std::string responseHead(int status, const std::string &type,
                                const std::vector<std::pair<std::string, std::string>> &headers = {}) {
  std::string out = std::to_string(status) + " ";
  detail::appendLine(out, type);
  out += '\n';
  for (auto &h : headers) {
    if (h.first.empty() || detail::isCors(h.first)) continue;
    detail::appendLine(out, h.first);
    out += ": ";
    detail::appendLine(out, h.second);
    out += '\n';
  }
  out += '\n';
  return out;
}

class Chunker {
 public:
  Chunker(uint16_t id, size_t payload) : id_(id), payload_(payload ? payload : 1) {}

  void feed(const char *data, size_t n, bool final = false) {
    if (pos_ == buf_.size()) { buf_.clear(); pos_ = 0; }
    else if (pos_ > payload_) { buf_.erase(0, pos_); pos_ = 0; }
    buf_.append(data, n);
    final_ = final_ || final;
  }

  bool ready() const {
    return !error_ && !sentLast_ && (buf_.size() - pos_ > payload_ || final_);
  }

  size_t next(uint8_t *out, size_t outCap) {
    if (!ready()) return 0;
    size_t pending = buf_.size() - pos_;
    size_t n = pending < payload_ ? pending : payload_;
    bool last = final_ && pending <= payload_;
    if (outCap < kHeaderLen + n || (index_ == kMaxIndex && !last)) {
      error_ = true;
      return 0;
    }
    writeHeader(out, FrameHeader{id_, index_, last});
    memcpy(out + kHeaderLen, buf_.data() + pos_, n);
    pos_ += n;
    index_++;
    sentLast_ = last;
    return kHeaderLen + n;
  }

  bool error() const { return error_; }
  bool done() const { return sentLast_; }

 private:
  std::string buf_;
  size_t pos_ = 0;
  uint16_t id_, index_ = 0;
  size_t payload_;
  bool final_ = false, sentLast_ = false, error_ = false;
};

struct Live {
  bool extracting = false, pumpRunning = false, steam = false, manual = false;
  bool scaleWeightValid = false, profileActive = false, replayArmed = false, wifiConnected = false;
  uint16_t changeCounter = 0;
  float tempC = 0, targetTempC = 0;
  float pressureBar = 0;
  float targetPressureBar = NAN;
  float weightG = 0;
  uint32_t extractionMs = 0;
  int phase = -1;
  int pumpPower = 0;
  float manualBar = 0;
  int scaleBattery = -1;
  long wifiSecondsLeft = -1;
};

constexpr uint16_t kTempInvalid = 0x8000;

inline float liveTempC(bool probeFault, float c) { return probeFault ? NAN : c; }

namespace detail {
inline long scaled(float v, float k, long lo, long hi) {
  if (std::isnan(v)) return 0;
  float x = v * k;
  if (x <= (float)lo) return lo;
  if (x >= (float)hi) return hi;
  return lroundf(x);
}
inline void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8); }
inline uint16_t temp10(float v) {
  return std::isnan(v) ? kTempInvalid : (uint16_t)(int16_t)scaled(v, 10, -32767, 32767);
}
}  // namespace detail

inline size_t encodeLive(const Live &l, uint8_t out[24]) {
  using namespace detail;
  out[0] = 1;
  out[1] = (uint8_t)((l.extracting ? 0x01 : 0) | (l.pumpRunning ? 0x02 : 0) | (l.steam ? 0x04 : 0) |
                     (l.manual ? 0x08 : 0) | (l.scaleWeightValid ? 0x10 : 0) | (l.profileActive ? 0x20 : 0) |
                     (l.replayArmed ? 0x40 : 0) | (l.wifiConnected ? 0x80 : 0));
  put16(out + 2, l.changeCounter);
  put16(out + 4, temp10(l.tempC));
  put16(out + 6, temp10(l.targetTempC));
  put16(out + 8, (uint16_t)scaled(l.pressureBar, 100, 0, 65535));
  put16(out + 10, std::isnan(l.targetPressureBar) || l.targetPressureBar < 0
                      ? (uint16_t)0xFFFF
                      : (uint16_t)scaled(l.targetPressureBar, 100, 0, 65534));
  put16(out + 12, (uint16_t)(int16_t)scaled(l.weightG, 10, -32768, 32767));
  for (int i = 0; i < 4; i++) out[14 + i] = (uint8_t)(l.extractionMs >> (8 * i));
  out[18] = (uint8_t)(int8_t)(l.phase < -1 ? -1 : l.phase > 127 ? 127 : l.phase);
  out[19] = (uint8_t)(l.pumpPower < 0 ? 0 : l.pumpPower > 100 ? 100 : l.pumpPower);
  out[20] = (uint8_t)scaled(l.manualBar, 10, 0, 255);
  out[21] = l.scaleBattery < 0 ? 255 : (uint8_t)(l.scaleBattery > 254 ? 254 : l.scaleBattery);
  put16(out + 22, l.wifiSecondsLeft < 0 ? (uint16_t)0xFFFF
                                        : (uint16_t)(l.wifiSecondsLeft > 65534 ? 65534 : l.wifiSecondsLeft));
  return 24;
}

inline bool pairingAllowed(uint32_t nowMs, uint32_t windowMs) { return nowMs < windowMs; }

inline bool keepLink(bool windowOpen, bool encrypted, bool bonded) {
  return windowOpen || (encrypted && bonded);
}

}  // namespace bleproto
