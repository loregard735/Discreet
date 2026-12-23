#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>

#include "BleProtocol.h"

namespace blepolicy {

constexpr uint32_t kEncryptGraceMs = 30000;
constexpr uint32_t kLiveIdleMs = 200;
constexpr uint32_t kLiveShotMs = 50;
constexpr int kLiveReserveBlocks = 4;
constexpr int kResponseReserveBlocks = kLiveReserveBlocks + 2;

inline uint32_t elapsedSince(uint32_t nowMs, uint32_t thenMs) {
  int32_t d = (int32_t)(nowMs - thenMs);
  return d > 0 ? (uint32_t)d : 0;
}

class PairingWindow {
 public:
  explicit PairingWindow(uint32_t windowMs) : windowMs_(windowMs) {}
  // May be called again to move the opening; a window that already closed stays closed.
  void start(uint32_t nowMs) {
    if (started_.load(std::memory_order_acquire)) open(nowMs);
    startMs_.store(nowMs, std::memory_order_relaxed);
    started_.store(true, std::memory_order_release);
  }
  bool open(uint32_t nowMs) {
    if (!started_.load(std::memory_order_acquire)) return false;
    if (latchedClosed_.load(std::memory_order_relaxed)) return false;
    int32_t since = (int32_t)(nowMs - startMs_.load(std::memory_order_relaxed));
    if (since < 0) return false;
    if (bleproto::pairingAllowed((uint32_t)since, windowMs_)) return true;
    latchedClosed_.store(true, std::memory_order_relaxed);
    return false;
  }

 private:
  const uint32_t windowMs_;
  std::atomic<uint32_t> startMs_{0};
  std::atomic<bool> started_{false};
  std::atomic<bool> latchedClosed_{false};
};

constexpr long kMinWifiSecondsForOta = 60;
constexpr long kMaxSwitchSecondsBeforeMillisWrap = 1000000;

inline int clampBluetoothOnlyAfterS(long s) {
  if (s <= 0) return 0;
  if (s < kMinWifiSecondsForOta) return (int)kMinWifiSecondsForOta;
  if (s > kMaxSwitchSecondsBeforeMillisWrap) return (int)kMaxSwitchSecondsBeforeMillisWrap;
  return (int)s;
}

inline uint32_t scaleSearchStartMs(int bluetoothOnlyAfterS, uint32_t warmUpMs) {
  if (bluetoothOnlyAfterS <= 0) return warmUpMs;
  uint32_t switchMs = (uint32_t)bluetoothOnlyAfterS * 1000u;
  return switchMs < warmUpMs ? switchMs : warmUpMs;
}

enum class Link { KEEP, DROP_UNENCRYPTED, DROP_UNBONDED, DROP_REPLACED };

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

struct StoreLink {
  bool phone;
  bool alreadyRefused;
};

// links: every link whose peer address matches the record's. Two can share an address.
inline bool refuseStore(const StoreLink *links, int count, bool windowOpen, bool keyRecord) {
  for (int i = 0; i < count; i++)
    if (links[i].phone && (links[i].alreadyRefused || (keyRecord && !windowOpen))) return true;
  return false;
}

// The host writes a pairing's keys and reports its encryption back to back, so the next
// authentication from that peer is the link whose keys were refused. Host task only.
class RefusedPairing {
 public:
  void keysRefused(const uint8_t peer[6]) {
    memcpy(peer_, peer, 6);
    pending_ = true;
  }
  bool takeIfFrom(const uint8_t idAddr[6], const uint8_t overTheAirAddr[6]) {
    bool from = pending_ && (memcmp(peer_, idAddr, 6) == 0 || memcmp(peer_, overTheAirAddr, 6) == 0);
    pending_ = false;
    return from;
  }

 private:
  uint8_t peer_[6] = {0};
  bool pending_ = false;
};

constexpr uint32_t kRedialBackoffMs = 60000;

inline bool inBackoff(bool known, uint32_t nowMs, uint32_t sinceMs) {
  return known && nowMs - sinceMs < kRedialBackoffMs;
}

enum class Admit { ACCEPT, PROVISIONAL, REFUSE_BUSY, DROP_REFUSED, DROP_BUSY_REDIAL };

inline Admit admitPhone(int phoneLinks, bool samePhoneAsHeld, bool refusedRedial, bool busyRedial) {
  if (refusedRedial) return Admit::DROP_REFUSED;
  bool provisional = phoneLinks == 1 && samePhoneAsHeld;
  if (busyRedial && !provisional) return Admit::DROP_BUSY_REDIAL;
  if (phoneLinks == 0) return Admit::ACCEPT;
  return provisional ? Admit::PROVISIONAL : Admit::REFUSE_BUSY;
}

inline bool shouldBackoffBusyPhone(Admit a, bool samePhoneAsHeld) { return a == Admit::REFUSE_BUSY && !samePhoneAsHeld; }

inline bool busyBackoffStays(bool backoffOn, bool heldPhoneLeft, int currentLinks) {
  return backoffOn && !heldPhoneLeft && currentLinks > 0;
}

enum class Provisional { WAIT, REPLACE_HELD_NOW, DROP };

inline Provisional replaceHeldOnlyOnceEncryptedAndBonded(bool encrypted, bool bondedNotRefused,
                                                        uint32_t sinceConnectMs) {
  if (encrypted) return bondedNotRefused ? Provisional::REPLACE_HELD_NOW : Provisional::DROP;
  return sinceConnectMs >= kEncryptGraceMs ? Provisional::DROP : Provisional::WAIT;
}

constexpr int kMaxLinksWhileAdvertising = 1;

inline bool shouldAdvertise(int phoneLinks) { return phoneLinks <= kMaxLinksWhileAdvertising; }

inline bool canSendLive(int freeBlocks) { return freeBlocks >= kLiveReserveBlocks; }

inline bool canSendResponse(int freeBlocks) { return freeBlocks >= kResponseReserveBlocks; }

}
