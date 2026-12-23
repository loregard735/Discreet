#include "BleLink.h"

#include <atomic>
#include <memory>
#include <new>

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <SD.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "nimble/nimble/host/include/host/ble_hs.h"

#include "BleBonds.h"
#include "BleCore.h"
#include "BlePolicy.h"
#include "BleProtocol.h"
#include "BleScale.h"
#include "Heater.h"
#include "LoadCell.h"
#include "Profiles.h"
#include "Pump.h"
#include "Replay.h"
#include "Request.h"
#include "Routes.h"
#include "Shot.h"
#include "Steam.h"
#include "Storage.h"
#include "WebLog.h"
#include "WifiLink.h"

static std::atomic<uint16_t> changes{0};

void bumpChangeCounter() { changes.fetch_add(1, std::memory_order_relaxed); }

uint16_t changeCounter() { return changes.load(std::memory_order_relaxed); }

namespace {

const char *const SERVICE_UUID = "d15c0001-7e57-4b1d-9a3c-5e2f8a6b4c01";
const char *const REQUEST_UUID = "d15c0002-7e57-4b1d-9a3c-5e2f8a6b4c01";
const char *const RESPONSE_UUID = "d15c0003-7e57-4b1d-9a3c-5e2f8a6b4c01";
const char *const LIVE_UUID = "d15c0004-7e57-4b1d-9a3c-5e2f8a6b4c01";

const UBaseType_t QUEUE_LEN = 32;
const uint32_t STACK_BYTES = 8192;
const UBaseType_t PRIORITY = 1;
const BaseType_t CORE = 0;
const uint16_t MAX_WRITE = 512;
const uint16_t DEFAULT_MTU = 23;
const uint16_t MAX_MTU = 247;
const size_t MAX_FRAME = MAX_MTU - 3;
const size_t SLICE = 2048;
const uint32_t RETRY_MS = 5;
const uint32_t GIVE_UP_MS = 2000;
const uint32_t IDLE_WAIT_MS = 500;
const uint32_t LOG_EVERY_MS = 5000;
const uint32_t ADV_CHECK_MS = 1000;
const uint32_t FIRST_ADV_WAIT_MS = 2000;
const uint32_t DROP_RETRY_MS = 3000;
const int MAX_PEERS = CONFIG_BT_NIMBLE_MAX_CONNECTIONS;
const size_t LIVE_LEN = 24;

blepolicy::PairingWindow pairing(WIFI_ONLY_MS);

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
  uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
  uint16_t mtu = DEFAULT_MTU;
  uint32_t gen = 0;
  uint32_t connectedMs = 0;
  uint8_t addr[6] = {0};
  bool encrypted = false, bonded = false, refused = false, live = false, replaced = false, provisional = false;
};

class PhonePeerTable {
 public:
  Stamp connectedFromHostTask(uint16_t handle, const uint8_t overTheAirAddr[6], uint16_t mtu, uint32_t nowMs,
                              blepolicy::Admit &verdict) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int phoneLinks = 0, held = -1, slot = -1;
    for (int i = 0; i < MAX_PEERS; i++) {
      const PeerState &q = peers_[i];
      if (q.handle == BLE_HS_CONN_HANDLE_NONE) {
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
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  bool promoteForBleTask(Stamp s) {
    bool done = false;
    portENTER_CRITICAL(&mux_);
    PeerState &n = peers_[s.slot];
    if (n.gen == s.gen && n.handle != BLE_HS_CONN_HANDLE_NONE && n.provisional) {
      n.provisional = false;
      for (int i = 0; i < MAX_PEERS; i++)
        if (i != s.slot && peers_[i].handle != BLE_HS_CONN_HANDLE_NONE && !peers_[i].provisional)
          peers_[i].replaced = true;
      done = true;
    }
    portEXIT_CRITICAL(&mux_);
    return done;
  }

  Stamp disconnectedFromHostTask(uint16_t handle) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) {
      busyKnown_ = blepolicy::clearBackoffWhenHeldPhoneLeft(busyKnown_, !peers_[i].replaced && !peers_[i].provisional);
      PeerState p;
      p.gen = peers_[i].gen + 1;
      peers_[i] = p;
      s = Stamp(i, p.gen);
    }
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  Stamp mtuFromHostTask(uint16_t handle, uint16_t mtu) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) {
      peers_[i].mtu = clampMtu(mtu);
      s = Stamp(i, peers_[i].gen);
    }
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  Stamp securityFromHostTask(uint16_t handle, bool encrypted, bool bonded, bool &refused) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    refused = false;
    if (i >= 0) {
      peers_[i].encrypted = encrypted;
      peers_[i].bonded = bonded;
      refused = peers_[i].refused;
      s = Stamp(i, peers_[i].gen);
    }
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  void liveFromHostTask(uint16_t handle, bool on) {
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) peers_[i].live = on;
    portEXIT_CRITICAL(&mux_);
  }

  bool refusedFromHostTask(uint16_t handle) {
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    bool r = i >= 0 && peers_[i].refused;
    portEXIT_CRITICAL(&mux_);
    return r;
  }

  void refuseFromHostTask(uint16_t handle, uint32_t nowMs) {
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) {
      peers_[i].refused = true;
      memcpy(refusedAddr_, peers_[i].addr, 6);
      refusedAtMs_ = nowMs;
      refusedKnown_ = true;
    }
    portEXIT_CRITICAL(&mux_);
  }

  int handlesProvisionalFirst(uint16_t out[MAX_PEERS]) {
    int n = 0;
    portENTER_CRITICAL(&mux_);
    for (int pass = 0; pass < 2; pass++)
      for (int i = 0; i < MAX_PEERS; i++) {
        const PeerState &q = peers_[i];
        if (q.handle != BLE_HS_CONN_HANDLE_NONE && !q.replaced && q.provisional == (pass == 0)) out[n++] = q.handle;
      }
    portEXIT_CRITICAL(&mux_);
    return n;
  }

  Stamp stampFromHostTask(uint16_t handle) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) s = Stamp(i, peers_[i].gen);
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  bool currentForBleTask(Stamp s, PeerState &out) {
    if (!s.valid()) return false;
    portENTER_CRITICAL(&mux_);
    out = peers_[s.slot];
    portEXIT_CRITICAL(&mux_);
    return out.gen == s.gen && out.handle != BLE_HS_CONN_HANDLE_NONE;
  }

  bool currentForBleTask(Stamp s, uint16_t &handle, uint16_t &mtu) {
    PeerState p;
    bool same = currentForBleTask(s, p);
    handle = p.handle;
    mtu = p.mtu;
    return same;
  }

  Stamp latestForBleTask(int slot) {
    portENTER_CRITICAL(&mux_);
    Stamp s(slot, peers_[slot].gen);
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  int linksForBleTask() {
    int n = 0;
    portENTER_CRITICAL(&mux_);
    for (int i = 0; i < MAX_PEERS; i++) n += peers_[i].handle != BLE_HS_CONN_HANDLE_NONE;
    portEXIT_CRITICAL(&mux_);
    return n;
  }

 private:
  static uint16_t clampMtu(uint16_t mtu) { return mtu >= DEFAULT_MTU ? mtu : DEFAULT_MTU; }

  int find(uint16_t handle) const {
    for (int i = 0; i < MAX_PEERS; i++)
      if (peers_[i].handle == handle) return i;
    return -1;
  }

  PeerState peers_[MAX_PEERS];
  uint8_t refusedAddr_[6] = {0};
  uint32_t refusedAtMs_ = 0;
  bool refusedKnown_ = false;
  uint8_t busyAddr_[6] = {0};
  uint32_t busyAtMs_ = 0;
  bool busyKnown_ = false;
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};

PhonePeerTable peers;

enum Kind : uint8_t { FRAME, CONNECTED, DISCONNECTED, MTU_CHANGED, SECURITY, ADVERTISE };

struct Event {
  Kind kind;
  Stamp who;
  union {
    struct {
      uint8_t *data;
      uint16_t len;
    } frame;
    struct {
      uint16_t mtu;
      uint8_t addr[6];
      bool provisional;
    } connected;
    struct {
      uint16_t reason;
      uint8_t addr[6];
    } disconnected;
    struct {
      uint16_t mtu;
    } mtuChanged;
    struct {
      bool encrypted, bonded, refused;
    } security;
  };
};

QueueHandle_t events = nullptr;
NimBLECharacteristic *responseChr = nullptr;
NimBLECharacteristic *liveChr = nullptr;
volatile uint32_t droppedFrames = 0;
volatile uint32_t droppedEvents = 0;
volatile uint32_t secondPhones = 0;
volatile uint32_t refusedRedials = 0;
std::atomic<bool> advertisingStarted{false};
int (*configStoreWrite)(int, const union ble_store_value *) = nullptr;

// Wraps the store's write: the only point where a new bond becomes permanent. The host
// asks no one before answering a pairing request, and ble_hs_cfg.sm_bonding is global,
// so turning it off would also stop a new scale from bonding.
// Runs on the host task with the host mutex held; ble_gap_conn_find takes it again, which
// the recursive mutex allows but BLE_HS_DEBUG asserts against.
#if MYNEWT_VAL(BLE_HS_DEBUG)
#error "guardedStoreWrite nests the host lock (ble_gap_conn_find)"
#endif
int guardedStoreWrite(int type, const union ble_store_value *val) {
  const ble_addr_t *peer = bleStorePeer(type, val);
  uint16_t handles[MAX_PEERS];
  int n = peer ? peers.handlesProvisionalFirst(handles) : 0;
  for (int i = 0; i < n; i++) {
    ble_gap_conn_desc d;
    if (ble_gap_conn_find(handles[i], &d) != 0) continue;
    if (memcmp(d.peer_id_addr.val, peer->val, 6) && memcmp(d.peer_ota_addr.val, peer->val, 6)) continue;
    bool key = type == BLE_STORE_OBJ_TYPE_OUR_SEC || type == BLE_STORE_OBJ_TYPE_PEER_SEC;
    if (!blepolicy::refuseStore(d.role == BLE_GAP_ROLE_SLAVE, pairing.open(millis()), key,
                                peers.refusedFromHostTask(handles[i])))
      break;
    peers.refuseFromHostTask(handles[i], millis());
    return BLE_HS_EREJECT;
  }
  return configStoreWrite(type, val);
}

void postFromHostTask(Event &e) {
  if (xQueueSend(events, &e, 0) == pdTRUE) return;
  if (e.kind == FRAME) {
    free(e.frame.data);
    droppedFrames = droppedFrames + 1;
  } else {
    droppedEvents = droppedEvents + 1;
  }
}

class ServerCallbacks : public NimBLEServerCallbacks {
  static void refuseWithoutEnteringTable(NimBLEServer *server, uint16_t handle, blepolicy::Admit verdict) {
    server->disconnect(handle);
    if (verdict == blepolicy::Admit::DROP_REFUSED) refusedRedials = refusedRedials + 1;
    else secondPhones = secondPhones + 1;
  }

  void onConnect(NimBLEServer *server, NimBLEConnInfo &info) override {
    if (!info.isSlave()) return;
    Event e{};
    e.kind = CONNECTED;
    e.connected.mtu = info.getMTU();
    memcpy(e.connected.addr, info.getAddress().getVal(), 6);
    blepolicy::Admit verdict;
    e.who = peers.connectedFromHostTask(info.getConnHandle(), e.connected.addr, e.connected.mtu, millis(), verdict);
    if (!e.who.valid()) {
      refuseWithoutEnteringTable(server, info.getConnHandle(), verdict);
      return;
    }
    e.connected.provisional = verdict == blepolicy::Admit::PROVISIONAL;
    if (e.who.valid()) postFromHostTask(e);
  }

  void onDisconnect(NimBLEServer *, NimBLEConnInfo &info, int reason) override {
    Event e{};
    e.kind = DISCONNECTED;
    e.disconnected.reason = (uint16_t)reason;
    memcpy(e.disconnected.addr, info.getAddress().getVal(), 6);
    e.who = peers.disconnectedFromHostTask(info.getConnHandle());
    if (!e.who.valid()) e.kind = ADVERTISE;
    postFromHostTask(e);
  }

  void onMTUChange(uint16_t mtu, NimBLEConnInfo &info) override {
    Event e{};
    e.kind = MTU_CHANGED;
    e.mtuChanged.mtu = mtu;
    e.who = peers.mtuFromHostTask(info.getConnHandle(), mtu);
    if (e.who.valid()) postFromHostTask(e);
  }

  void onAuthenticationComplete(NimBLEConnInfo &info) override {
    Event e{};
    e.kind = SECURITY;
    e.security.encrypted = info.isEncrypted();
    e.security.bonded = info.isBonded();
    e.who = peers.securityFromHostTask(info.getConnHandle(), e.security.encrypted, e.security.bonded,
                                       e.security.refused);
    if (e.who.valid()) postFromHostTask(e);
  }
};

class LiveCallbacks : public NimBLECharacteristicCallbacks {
  void onSubscribe(NimBLECharacteristic *, NimBLEConnInfo &info, uint16_t subValue) override {
    peers.liveFromHostTask(info.getConnHandle(), (subValue & 1) != 0);
  }
};

class RequestCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *chr, NimBLEConnInfo &info) override {
    Event e{};
    e.kind = FRAME;
    e.who = peers.stampFromHostTask(info.getConnHandle());
    if (!e.who.valid()) return;
    NimBLEAttValue v = chr->getValue();
    if (v.size() == 0) return;
    e.frame.len = v.size();
    e.frame.data = (uint8_t *)malloc(v.size());
    if (!e.frame.data) {
      droppedFrames = droppedFrames + 1;
      return;
    }
    memcpy(e.frame.data, v.data(), v.size());
    postFromHostTask(e);
  }
};

ServerCallbacks serverCallbacks;
RequestCallbacks requestCallbacks;
LiveCallbacks liveCallbacks;

// 64-bit reads are two loads on this core: a write from the loop between them tears the value.
double settled(const double &v) {
  const volatile double *p = &v;
  double a = *p;
  for (int i = 0; i < 3; i++) {
    double b = *p;
    if (memcmp(&a, &b, sizeof a) == 0) break;
    a = b;
  }
  return a;
}

void buildLive(uint8_t out[LIVE_LEN]) {
  bleproto::Live l;
  bool shot = acDetected;
  bool scale = scaleConnected, cell = loadCellValid;
  bool steam = steamMode;
  int off = offset;
  l.extracting = shot;
  l.pumpRunning = shotPumpRunning();
  l.steam = steam;
  l.manual = manualOn;
  l.scaleWeightValid = scale || cell;
  l.profileActive = profileOn;
  l.replayArmed = replayArmed();
  l.wifiConnected = WiFi.status() == WL_CONNECTED;
  l.changeCounter = changeCounter();
  l.tempC = bleproto::liveTempC(probeFault, (float)(settled(input) - off));
  l.targetTempC = (float)((steam ? settled(setpoint) : settled(setpointBoot)) - off);
  l.pressureBar = (float)settled(currentPressure);
  l.targetPressureBar = livePumpPressureTarget();
  l.weightG = scale ? scaleWeight : cell ? loadCellWeight : 0;
  if (shot) {
    uint32_t ms = millis() - (uint32_t)acDetectedTime;
    l.extractionMs = ms < 0x80000000u ? ms : 0;
  }
  bool profileShown = replayMode() == REPLAY_PROFILE || profileOn;
  l.phase = shot && profileShown ? profileRunner.phase() : -1;
  l.pumpPower = l.pumpRunning ? (int)lroundf(prof::PumpCtl::dimmerToPower(pumppower)) : 0;
  l.manualBar = manualBar;
  l.scaleBattery = scale ? scaleBattery : -1;
  l.wifiSecondsLeft = wifiOffInS();
  bleproto::encodeLive(l, out);
}

class Link {
 public:
  void run() {
    syncAdvertising(millis());
    for (;;) {
      Event e;
      if (xQueueReceive(events, &e, pdMS_TO_TICKS(waitMs_)) == pdTRUE) handle(e);
      uint32_t now = millis();
      bool window = pairing.open(now);
      for (int s = 0; s < MAX_PEERS; s++) {
        Conn &c = conns_[s];
        Stamp latest = peers.latestForBleTask(s);
        if (c.who.slot != s || c.who.gen != latest.gen) c.restart(latest);
        else if (c.r.poll(now)) reply(c.who, c.r.failedId(), 400, "bad request");
        police(c, now, window);
      }
      live(now);
      syncAdvertising(now);
      reportDrops(now);
    }
  }

 private:
  struct Conn {
    bleproto::Reassembler r;
    Stamp who;
    uint32_t liveMs = 0, dropFailedMs = 0;
    bool dropping = false;

    void restart(Stamp s) {
      r.reset();
      who = s;
      liveMs = 0;
      dropFailedMs = 0;
      dropping = false;
    }
  };

  struct Gate {
    uint32_t lastMs = 0, held = 0;
    bool used = false;
    bool pass(uint32_t now, uint32_t &before) {
      if (used && now - lastMs < LOG_EVERY_MS) {
        held++;
        return false;
      }
      before = held;
      held = 0;
      used = true;
      lastMs = now;
      return true;
    }
  };

  void police(Conn &c, uint32_t now, bool window) {
    PeerState p;
    if (c.dropping || !peers.currentForBleTask(c.who, p)) return;
    if (c.dropFailedMs && now - c.dropFailedMs < DROP_RETRY_MS) return;
    uint32_t since = blepolicy::elapsedSince(millis(), p.connectedMs);
    blepolicy::Link v;
    if (p.replaced) {
      v = blepolicy::Link::DROP_REPLACED;
    } else if (p.provisional) {
      blepolicy::Provisional pv = blepolicy::replaceHeldOnlyOnceEncryptedAndBonded(p.encrypted, p.bonded && !p.refused, since);
      if (pv == blepolicy::Provisional::WAIT) return;
      if (pv == blepolicy::Provisional::REPLACE_HELD_NOW) {
        if (peers.promoteForBleTask(c.who)) Log.println("[ble] phone reconnected and bonded, its old link goes");
        return;
      }
      v = p.encrypted ? blepolicy::Link::DROP_UNBONDED : blepolicy::Link::DROP_UNENCRYPTED;
    } else {
      v = blepolicy::linkVerdict(window, p.encrypted, p.bonded && !p.refused, since);
    }
    if (v == blepolicy::Link::KEEP) return;
    uint32_t before;
    if (!NimBLEDevice::getServer()->disconnect(p.handle)) {
      c.dropFailedMs = now ? now : 1;
      if (dropFailLog_.pass(now, before))
        Log.printf("[ble] could not drop a link, retrying (+%u not shown)\n", (unsigned)before);
      return;
    }
    c.dropping = true;
    if (p.replaced) {
      Log.println("[ble] old link from the same phone dropped");
    } else if (p.refused) {
      if (refusedLog_.pass(now, before))
        Log.printf("[ble] pairing refused after the pairing window, link dropped (+%u not shown)\n", (unsigned)before);
    } else if (dropLog_.pass(now, before)) {
      Log.printf("[ble] link dropped by policy: %s (+%u not shown)\n",
                 v == blepolicy::Link::DROP_UNBONDED ? "encrypted but not bonded" : "not encrypted after 30 s",
                 (unsigned)before);
    }
  }

  bool accepts(const PeerState &p) {
    return !p.replaced && !p.provisional && blepolicy::acceptsRequests(pairing.open(millis()), p.encrypted, p.bonded && !p.refused);
  }

  void live(uint32_t now) {
    bool shot = acDetected;
    uint32_t period = blepolicy::livePeriodMs(shot);
    uint32_t wait = IDLE_WAIT_MS;
    uint8_t pkt[LIVE_LEN];
    bool built = false;
    for (int s = 0; s < MAX_PEERS; s++) {
      Conn &c = conns_[s];
      PeerState p;
      if (c.dropping || !peers.currentForBleTask(c.who, p) || !p.live || !accepts(p)) continue;
      if (!blepolicy::liveDue(now, c.liveMs, shot)) {
        uint32_t left = period - (now - c.liveMs);
        if (left < wait) wait = left;
        continue;
      }
      c.liveMs = now;
      if (period < wait) wait = period;
      if (!blepolicy::canSendLive(os_msys_num_free())) {
        liveSkipped_++;
        continue;
      }
      if (!built) {
        buildLive(pkt);
        built = true;
      }
      if (!liveChr->notify(pkt, LIVE_LEN, p.handle)) liveSkipped_++;
    }
    waitMs_ = wait ? wait : 1;
  }

  void syncAdvertising(uint32_t now) {
    if (!advNow_ && now - advCheckMs_ < ADV_CHECK_MS) return;
    advNow_ = false;
    advCheckMs_ = now;
    bool want = blepolicy::shouldAdvertise(peers.linksForBleTask());
    NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
    bool on = adv->isAdvertising();
    if (!want && on) adv->stop();
    else if (want && !on) on = adv->start();
    if (want && on) advertisingStarted.store(true, std::memory_order_release);
    uint32_t before;
    if (want && !on && advFailLog_.pass(now, before))
      Log.printf("[ble] advertising failed to start, retrying (+%u not shown)\n", (unsigned)before);
  }

  void handle(Event &e) {
    char addr[18];
    switch (e.kind) {
      case CONNECTED:
        advNow_ = true;
        Log.printf("[ble] phone connected %s, MTU %u%s\n", addrText(e.connected.addr, addr), e.connected.mtu,
                   e.connected.provisional ? ", same address as the held phone: replaces it once bonded" : "");
        return;
      case ADVERTISE:
        advNow_ = true;
        return;
      case DISCONNECTED:
        advNow_ = true;
        conns_[e.who.slot].restart(e.who);
        Log.printf("[ble] phone disconnected %s (reason 0x%x)\n", addrText(e.disconnected.addr, addr),
                   e.disconnected.reason);
        return;
      case MTU_CHANGED:
        Log.printf("[ble] MTU %u\n", e.mtuChanged.mtu);
        return;
      case SECURITY:
        Log.printf("[ble] phone %s%s\n", e.security.encrypted ? "encrypted" : "not encrypted",
                   e.security.refused ? ", new bond refused" : e.security.bonded ? ", bonded" : "");
        return;
      case FRAME:
        frame(e.who, e.frame.data, e.frame.len);
        free(e.frame.data);
        return;
    }
  }

  static const char *addrText(const uint8_t a[6], char out[18]) {
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    return out;
  }

  void frame(Stamp who, const uint8_t *data, uint16_t len) {
    PeerState p;
    if (!peers.currentForBleTask(who, p) || !accepts(p)) return;
    Conn &c = conns_[who.slot];
    if (c.who.gen != who.gen) c.restart(who);
    bleproto::Reassembler::Result res;
    try {
      res = c.r.add(data, len, millis());
    } catch (const std::bad_alloc &) {
      bleproto::FrameHeader h;
      c.r.reset();
      if (!bleproto::readHeader(data, len, h)) return;
      c.r.abandon(h.id);
      reply(who, h.id, 503, "busy");
      return;
    }
    if (c.r.failed()) reply(who, c.r.failedId(), 400, "bad request");
    if (res == bleproto::Reassembler::DONE) respond(who, c);
  }

  void respond(Stamp who, Conn &c) {
    uint16_t id = c.r.id();
    comm::Response res;
    try {
      comm::Request req;
      bool ok = comm::parseRequest(c.r.take(), req);
      if (!ok) {
        res.status = 400;
        res.body = "bad request";
      } else {
        req.viaBle = true;
        res = serveRequest(req);
      }
    } catch (const std::bad_alloc &) {
      c.r.reset();
      res = comm::Response();
      res.status = 503;
      res.body = "busy";
    }
    send(who, id, res);
  }

  void reply(Stamp who, uint16_t id, int status, const char *body) {
    comm::Response res;
    res.status = status;
    res.body = body;
    send(who, id, res);
  }

  void send(Stamp who, uint16_t id, comm::Response &res) {
    uint16_t handle, mtu;
    if (!peers.currentForBleTask(who, handle, mtu)) return;
    size_t payload = (mtu > MAX_MTU ? MAX_MTU : mtu) - 3 - bleproto::kHeaderLen;
    bool done;
    try {
      bleproto::Chunker ch(id, payload);
      done = res.file.empty() ? sendBody(who, ch, res) : sendFile(who, ch, res);
    } catch (const std::bad_alloc &) {
      done = false;
    }
    if (!done) abandoned(id);
  }

  bool sendBody(Stamp who, bleproto::Chunker &ch, comm::Response &res) {
    std::string head = bleproto::responseHead(res.status, res.type.empty() ? "text/html" : res.type, res.headers);
    ch.feed(head.data(), head.size(), res.body.empty());
    for (size_t off = 0; off < res.body.size();) {
      if (!drain(who, ch)) return false;
      size_t n = res.body.size() - off < SLICE ? res.body.size() - off : SLICE;
      ch.feed(res.body.data() + off, n, off + n == res.body.size());
      off += n;
    }
    return drain(who, ch);
  }

  bool sendFile(Stamp who, bleproto::Chunker &ch, comm::Response &res) {
    size_t size = 0;
    bool found;
    {
      SdLock lock;
      File f = SD.open(res.file.c_str());
      found = f && !f.isDirectory();
      if (found) size = f.size();
      if (f) f.close();
    }
    if (!found) {
      comm::Response nf;
      nf.status = 404;
      nf.body = "File Not Found";
      return sendBody(who, ch, nf);
    }
    std::unique_ptr<uint8_t[]> block(new (std::nothrow) uint8_t[SLICE]);
    if (!block) {
      comm::Response busy;
      busy.status = 503;
      busy.body = "busy";
      return sendBody(who, ch, busy);
    }
    std::string head = bleproto::responseHead(res.status, res.type, res.headers);
    ch.feed(head.data(), head.size(), size == 0);
    for (size_t off = 0; off < size;) {
      if (!drain(who, ch)) return false;
      size_t want = size - off < SLICE ? size - off : SLICE, got = 0;
      {
        SdLock lock;
        File f = SD.open(res.file.c_str());
        if (f) {
          if (f.seek(off)) got = f.read(block.get(), want);
          f.close();
        }
      }
      if (got == 0) return false;
      off += got;
      ch.feed((const char *)block.get(), got, off >= size);
    }
    return drain(who, ch);
  }

  bool drain(Stamp who, bleproto::Chunker &ch) {
    while (ch.ready()) {
      size_t n = ch.next(buf_, sizeof(buf_));
      if (n == 0 || !notify(who, n)) return false;
    }
    return !ch.error();
  }

  bool notify(Stamp who, size_t n) {
    uint32_t start = millis();
    for (;;) {
      live(millis());
      uint16_t handle, mtu;
      if (!peers.currentForBleTask(who, handle, mtu)) return false;
      if (blepolicy::canSendResponse(os_msys_num_free()) && responseChr->notify(buf_, n, handle)) return true;
      if (millis() - start >= GIVE_UP_MS) return false;
      vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
    }
  }

  void abandoned(uint16_t id) {
    uint32_t now = millis();
    abandonedCount_++;
    if (abandonLogMs_ && now - abandonLogMs_ < LOG_EVERY_MS) return;
    abandonLogMs_ = now ? now : 1;
    Log.printf("[ble] response %u abandoned (%u since last report)\n", id, (unsigned)abandonedCount_);
    abandonedCount_ = 0;
  }

  void reportDrops(uint32_t now) {
    uint32_t f = droppedFrames, e = droppedEvents, p = secondPhones, r = refusedRedials;
    bool news = f != reportedFrames_ || e != reportedEvents_ || p != reportedPhones_ || r != reportedRedials_ ||
                liveSkipped_;
    if (!news || now - dropLogMs_ < LOG_EVERY_MS) return;
    if (f != reportedFrames_ || e != reportedEvents_)
      Log.printf("[ble] dropped %u request frame(s), %u connection event(s)\n", (unsigned)(f - reportedFrames_),
                 (unsigned)(e - reportedEvents_));
    if (p != reportedPhones_)
      Log.printf("[ble] second phone refused %u time(s)\n", (unsigned)(p - reportedPhones_));
    if (r != reportedRedials_)
      Log.printf("[ble] phone refused after the pairing window redialled, dropped %u time(s)\n",
                 (unsigned)(r - reportedRedials_));
    if (liveSkipped_) Log.printf("[ble] %u live packet(s) skipped, no buffer\n", (unsigned)liveSkipped_);
    reportedFrames_ = f;
    reportedEvents_ = e;
    reportedPhones_ = p;
    reportedRedials_ = r;
    liveSkipped_ = 0;
    dropLogMs_ = now;
  }

  Conn conns_[MAX_PEERS];
  uint8_t buf_[bleproto::kHeaderLen + MAX_FRAME];
  uint32_t abandonedCount_ = 0, abandonLogMs_ = 0, reportedFrames_ = 0, reportedEvents_ = 0, dropLogMs_ = 0;
  uint32_t reportedPhones_ = 0, reportedRedials_ = 0, liveSkipped_ = 0, advCheckMs_ = 0, waitMs_ = IDLE_WAIT_MS;
  bool advNow_ = true;
  Gate refusedLog_, dropLog_, dropFailLog_, advFailLog_;
};

void bleTask(void *) {
  Link link;
  link.run();
}

}

static TaskHandle_t bleTaskH = nullptr;
static bool serverReady = false;

TaskHandle_t bleLinkTaskHandle() { return bleTaskH; }

void bleLinkRegister() {
  if (events) return;
  events = xQueueCreate(QUEUE_LEN, sizeof(Event));
  if (!events) {
    Log.println("[ble] no memory for the frame queue");
    return;
  }
  NimBLEServer *server = NimBLEDevice::createServer();
  configStoreWrite = ble_hs_cfg.store_write_cb;
  ble_hs_cfg.store_write_cb = guardedStoreWrite;
  server->setCallbacks(&serverCallbacks, false);
  server->advertiseOnDisconnect(false);
  NimBLEService *svc = server->createService(SERVICE_UUID);
  NimBLECharacteristic *req = svc->createCharacteristic(
      REQUEST_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC, MAX_WRITE);
  req->setCallbacks(&requestCallbacks);
  responseChr = svc->createCharacteristic(
      RESPONSE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::NOTIFY, MAX_FRAME);
  liveChr = svc->createCharacteristic(
      LIVE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::NOTIFY, LIVE_LEN);
  liveChr->setCallbacks(&liveCallbacks);
  serverReady = server->start();
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  adv->setName("Discreet");
  adv->addServiceUUID(SERVICE_UUID);
  if (!serverReady) Log.println("[ble] phone GATT server failed to start");
}

bool bleLinkBegin() {
  static bool begun = false;
  if (begun) return false;
  begun = true;
  if (!bleStarted() || !events || !serverReady) {
    Log.println("[ble] phone link not available");
    return false;
  }
  pairing.start(millis());
  if (xTaskCreatePinnedToCore(bleTask, "ble", STACK_BYTES, nullptr, PRIORITY, &bleTaskH, CORE) != pdPASS) {
    Log.println("[ble] no memory for the ble task");
    return false;
  }
  uint32_t t0 = millis();
  while (!advertisingStarted.load(std::memory_order_acquire) && millis() - t0 < FIRST_ADV_WAIT_MS)
    vTaskDelay(pdMS_TO_TICKS(10));
  bool ok = advertisingStarted.load(std::memory_order_acquire);
  Log.printf("[ble] phone link %s, pairing open for %lu min\n", ok ? "advertising" : "not advertising yet",
             (unsigned long)(WIFI_ONLY_MS / 60000));
  return ok;
}
