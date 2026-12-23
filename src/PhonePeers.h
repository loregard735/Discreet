#pragma once
#include <cstdint>
#include <cstring>

#include "BleBonds.h"
#include "BlePolicy.h"

namespace blepeers {

constexpr uint16_t kNoHandle = 0xFFFF;
constexpr uint16_t kDefaultMtu = 23;

// A connection as seen when an event was queued. Any connect or disconnect on the slot bumps
// its generation, so work stamped for an earlier connection no longer matches.
struct Stamp {
  Stamp() = default;
  Stamp(int slot, uint32_t gen) : slot((int8_t)slot), gen(gen) {}
  int8_t slot = -1;
  uint32_t gen = 0;
  bool valid() const { return slot >= 0; }
};

struct PeerState {
  uint16_t handle = kNoHandle;
  uint16_t mtu = kDefaultMtu;
  uint32_t gen = 0;
  uint32_t connectedMs = 0;
  uint8_t addr[6] = {0};
  bool encrypted = false, bonded = false, refused = false, live = false, replaced = false, provisional = false;
};

template <typename Lock, int MAX_PEERS>
class PhonePeerTable {
 public:
  Stamp connectedFromHostTask(uint16_t handle, const uint8_t overTheAirAddr[6], uint16_t mtu, uint32_t nowMs,
                              blepolicy::Admit &verdict) {
    Stamp s;
    lock_.enter();
    int phoneLinks = 0, held = -1, slot = -1;
    for (int i = 0; i < MAX_PEERS; i++) {
      const PeerState &q = peers_[i];
      if (q.handle == kNoHandle) {
        if (slot < 0) slot = i;
        continue;
      }
      if (q.replaced) continue;
      phoneLinks++;
      if (!q.provisional) held = i;
    }
    bool samePhone = held >= 0 && blebonds::sameAddr(peers_[held].addr, overTheAirAddr);
    bool refusedRedial = blepolicy::inBackoff(refusedKnown_, nowMs, refusedAtMs_) &&
                         blebonds::sameAddr(refusedAddr_, overTheAirAddr);
    bool busyRedial = blepolicy::inBackoff(busyKnown_, nowMs, busyAtMs_) && blebonds::sameAddr(busyAddr_, overTheAirAddr);
    verdict = blepolicy::admitPhone(phoneLinks, samePhone, refusedRedial, busyRedial);
    bool admitted = verdict == blepolicy::Admit::ACCEPT || verdict == blepolicy::Admit::PROVISIONAL;
    if (admitted && slot < 0) verdict = blepolicy::Admit::REFUSE_BUSY;
    if (verdict == blepolicy::Admit::DROP_REFUSED) refusedAtMs_ = nowMs;
    if (blepolicy::shouldBackoffBusyPhone(verdict, samePhone)) {
      memcpy(busyAddr_, overTheAirAddr, 6);
      busyAtMs_ = nowMs;
      busyKnown_ = true;
    }
    if (verdict == blepolicy::Admit::ACCEPT || verdict == blepolicy::Admit::PROVISIONAL) {
      PeerState p;
      p.handle = handle;
      memcpy(p.addr, overTheAirAddr, 6);
      p.mtu = clampMtu(mtu);
      p.gen = peers_[slot].gen + 1;
      p.connectedMs = nowMs;
      p.provisional = verdict == blepolicy::Admit::PROVISIONAL;
      peers_[slot] = p;
      s = Stamp(slot, p.gen);
    }
    lock_.exit();
    return s;
  }

  bool promoteForBleTask(Stamp s) {
    bool done = false;
    lock_.enter();
    PeerState &n = peers_[s.slot];
    if (n.gen == s.gen && n.handle != kNoHandle && n.provisional) {
      n.provisional = false;
      for (int i = 0; i < MAX_PEERS; i++)
        if (i != s.slot && peers_[i].handle != kNoHandle && !peers_[i].provisional)
          peers_[i].replaced = true;
      done = true;
    }
    lock_.exit();
    return done;
  }

  Stamp disconnectedFromHostTask(uint16_t handle) {
    Stamp s;
    lock_.enter();
    int i = find(handle);
    if (i >= 0) {
      bool heldPhoneLeft = !peers_[i].replaced && !peers_[i].provisional;
      PeerState p;
      p.gen = peers_[i].gen + 1;
      peers_[i] = p;
      s = Stamp(i, p.gen);
      if (heldPhoneLeft) holdRemainingProvisional();
      busyKnown_ = blepolicy::busyBackoffStays(busyKnown_, heldPhoneLeft, currentLinks());
    }
    lock_.exit();
    return s;
  }

  Stamp mtuFromHostTask(uint16_t handle, uint16_t mtu) {
    Stamp s;
    lock_.enter();
    int i = find(handle);
    if (i >= 0) {
      peers_[i].mtu = clampMtu(mtu);
      s = Stamp(i, peers_[i].gen);
    }
    lock_.exit();
    return s;
  }

  Stamp securityFromHostTask(uint16_t handle, bool encrypted, bool bonded, bool &refused) {
    Stamp s;
    lock_.enter();
    int i = find(handle);
    refused = false;
    if (i >= 0) {
      peers_[i].encrypted = encrypted;
      peers_[i].bonded = bonded;
      refused = peers_[i].refused;
      s = Stamp(i, peers_[i].gen);
    }
    lock_.exit();
    return s;
  }

  void liveFromHostTask(uint16_t handle, bool on) {
    lock_.enter();
    int i = find(handle);
    if (i >= 0) peers_[i].live = on;
    lock_.exit();
  }

  Stamp refuseFromHostTask(uint16_t handle, uint32_t nowMs, bool &encrypted) {
    Stamp s;
    lock_.enter();
    int i = find(handle);
    encrypted = false;
    if (i >= 0) {
      peers_[i].refused = true;
      encrypted = peers_[i].encrypted;
      s = Stamp(i, peers_[i].gen);
      bool wouldLockOutHeldPhone = peers_[i].provisional;
      if (!wouldLockOutHeldPhone) {
        memcpy(refusedAddr_, peers_[i].addr, 6);
        refusedAtMs_ = nowMs;
        refusedKnown_ = true;
      }
    }
    lock_.exit();
    return s;
  }

  bool refusedFromHostTask(uint16_t handle) {
    lock_.enter();
    int i = find(handle);
    bool r = i >= 0 && peers_[i].refused;
    lock_.exit();
    return r;
  }

  Stamp stampFromHostTask(uint16_t handle) {
    Stamp s;
    lock_.enter();
    int i = find(handle);
    if (i >= 0) s = Stamp(i, peers_[i].gen);
    lock_.exit();
    return s;
  }

  bool currentForBleTask(Stamp s, PeerState &out) {
    if (!s.valid()) return false;
    lock_.enter();
    out = peers_[s.slot];
    lock_.exit();
    return out.gen == s.gen && out.handle != kNoHandle;
  }

  bool currentForBleTask(Stamp s, uint16_t &handle, uint16_t &mtu) {
    PeerState p;
    bool same = currentForBleTask(s, p);
    handle = p.handle;
    mtu = p.mtu;
    return same;
  }

  Stamp latestForBleTask(int slot) {
    lock_.enter();
    Stamp s(slot, peers_[slot].gen);
    lock_.exit();
    return s;
  }

  int linksForBleTask() {
    int n = 0;
    lock_.enter();
    for (int i = 0; i < MAX_PEERS; i++) n += peers_[i].handle != kNoHandle;
    lock_.exit();
    return n;
  }

 private:
  static uint16_t clampMtu(uint16_t mtu) { return mtu >= kDefaultMtu ? mtu : kDefaultMtu; }

  int find(uint16_t handle) const {
    for (int i = 0; i < MAX_PEERS; i++)
      if (peers_[i].handle == handle) return i;
    return -1;
  }

  int currentLinks() const {
    int n = 0;
    for (const PeerState &q : peers_) n += q.handle != kNoHandle && !q.replaced;
    return n;
  }

  void holdRemainingProvisional() {
    for (PeerState &q : peers_)
      if (q.handle != kNoHandle && !q.replaced) q.provisional = false;
  }

  PeerState peers_[MAX_PEERS];
  uint8_t refusedAddr_[6] = {0};
  uint32_t refusedAtMs_ = 0;
  bool refusedKnown_ = false;
  uint8_t busyAddr_[6] = {0};
  uint32_t busyAtMs_ = 0;
  bool busyKnown_ = false;
  Lock lock_;
};

}
