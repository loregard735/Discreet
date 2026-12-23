#pragma once
#include <atomic>
#include <cstdint>

#include "BleProtocol.h"

namespace blepolicy {

constexpr uint32_t kEncryptGraceMs = 30000;
constexpr uint32_t kLiveIdleMs = 200;
constexpr uint32_t kLiveShotMs = 50;
constexpr int kResponseReserveBlocks = 4;
constexpr int kLiveReserveBlocks = kResponseReserveBlocks + 2;

inline uint32_t elapsedSince(uint32_t nowMs, uint32_t thenMs) {
  int32_t d = (int32_t)(nowMs - thenMs);
  return d > 0 ? (uint32_t)d : 0;
}

class PairingWindow {
 public:
  explicit PairingWindow(uint32_t windowMs) : windowMs_(windowMs) {}
  bool open(uint32_t nowMs) {
    if (latchedClosed_.load(std::memory_order_relaxed)) return false;
    if (bleproto::pairingAllowed(nowMs, windowMs_)) return true;
    latchedClosed_.store(true, std::memory_order_relaxed);
    return false;
  }

 private:
  const uint32_t windowMs_;
  std::atomic<bool> latchedClosed_{false};
};

enum class Link { KEEP, DROP_UNENCRYPTED, DROP_UNBONDED };

inline Link linkVerdict(bool windowOpen, bool encrypted, bool bonded, uint32_t sinceConnectMs) {
  if (!encrypted) return sinceConnectMs >= kEncryptGraceMs ? Link::DROP_UNENCRYPTED : Link::KEEP;
  return bleproto::keepLink(windowOpen, encrypted, bonded) ? Link::KEEP : Link::DROP_UNBONDED;
}

inline bool acceptsRequests(bool windowOpen, bool encrypted, bool bonded) {
  return encrypted && bleproto::keepLink(windowOpen, encrypted, bonded);
}

inline uint32_t livePeriodMs(bool extracting) { return extracting ? kLiveShotMs : kLiveIdleMs; }

inline bool liveDue(uint32_t nowMs, uint32_t lastMs, bool extracting) {
  return nowMs - lastMs >= livePeriodMs(extracting);
}

inline bool refuseStore(bool phoneLink, bool windowOpen, bool keyRecord, bool alreadyRefused) {
  return phoneLink && (alreadyRefused || (keyRecord && !windowOpen));
}

inline bool canSendLive(int freeBlocks) { return freeBlocks >= kLiveReserveBlocks; }

inline int pumpPercent(int dimmerPower) {
  if (dimmerPower <= 0) return 0;
  if (dimmerPower >= 255) return 100;
  return (dimmerPower * 100 + 127) / 255;
}

}
