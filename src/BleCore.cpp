#include "BleCore.h"

#include <Preferences.h>
#include <WiFi.h>

#include <atomic>

#include "nimble/nimble/host/include/host/ble_hs.h"

#include "BleBonds.h"
#include "BleLink.h"
#include "WebLog.h"
#include "WifiLink.h"

static std::atomic<bool> started{false};
static const SemaphoreHandle_t beginLock = xSemaphoreCreateMutex();
static portMUX_TYPE scaleMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t scaleVal[6];
static uint8_t scaleType = 0;
static bool scaleKnown = false;

static bool scaleCopy(uint8_t out[6]) {
  portENTER_CRITICAL(&scaleMux);
  bool known = scaleKnown;
  if (known) memcpy(out, scaleVal, 6);
  portEXIT_CRITICAL(&scaleMux);
  return known;
}

// Only the 6 address bytes are compared: the advertised type and the stored identity type
// can differ in encoding, and a clash with another device is not realistic.
bool bleIsScaleAddress(const NimBLEAddress& addr) {
  uint8_t s[6];
  return scaleCopy(s) && blebonds::sameAddr(s, addr.getVal());
}

static const char* NVS_NS = "discreet";
static const char* NVS_KEY = "scaleAddr";   // 7 bytes: type, then the address; all zero = none

static NimBLEAddress fromBytes(uint8_t type, const uint8_t val[6]) {
  ble_addr_t a;
  a.type = type;
  memcpy(a.val, val, 6);   // NimBLEAddress(const uint8_t*, type) would reverse them
  return NimBLEAddress(a);
}

static void saveScaleAddress(const uint8_t rec[7]) {
  Preferences prefs;
  if (!prefs.begin(NVS_NS, false)) return;
  prefs.putBytes(NVS_KEY, rec, 7);
  prefs.end();
}

void bleRememberScale(const NimBLEAddress& addr) {
  if (addr.isNull()) return;
  portENTER_CRITICAL(&scaleMux);
  bool same = scaleKnown && blebonds::sameAddr(scaleVal, addr.getVal()) && scaleType == addr.getType();
  if (!same) {
    memcpy(scaleVal, addr.getVal(), 6);
    scaleType = addr.getType();
    scaleKnown = true;
  }
  portEXIT_CRITICAL(&scaleMux);
  if (same) return;
  uint8_t rec[7];
  rec[0] = addr.getType();
  memcpy(rec + 1, addr.getVal(), 6);
  saveScaleAddress(rec);
  Log.printf("[ble] scale address saved: %s\n", addr.toString().c_str());
}

// Before phones could bond, every bond was a scale's: on the first boot with this code
// (no scaleAddr key yet) the newest bond is taken as the scale.
static void loadScaleAddress() {
  Preferences prefs;
  if (!prefs.begin(NVS_NS, false)) return;
  uint8_t rec[7] = {0};
  bool hasKey = prefs.isKey(NVS_KEY);
  size_t n = hasKey ? prefs.getBytes(NVS_KEY, rec, sizeof rec) : 0;
  prefs.end();
  if (!hasKey) {
    int bonds = NimBLEDevice::getNumBonds();
    NimBLEAddress newest = bonds > 0 ? NimBLEDevice::getBondedAddress(bonds - 1) : NimBLEAddress();
    if (newest.isNull()) saveScaleAddress(rec);
    else bleRememberScale(newest);
    return;
  }
  NimBLEAddress a = fromBytes(rec[0], rec + 1);
  if (n != sizeof rec || a.isNull()) return;
  portENTER_CRITICAL(&scaleMux);
  memcpy(scaleVal, rec + 1, 6);
  scaleType = rec[0];
  scaleKnown = true;
  portEXIT_CRITICAL(&scaleMux);
  Log.printf("[ble] scale address: %s\n", a.toString().c_str());
}

// The store callback runs deep in pairing on the host task; it only records what it did.
static portMUX_TYPE evictMux = portMUX_INITIALIZER_UNLOCKED;
static struct { bool pending; bool none; uint8_t val[6]; uint8_t type; int rc; } evicted;

static void recordEviction(const ble_addr_t* a, int rc) {
  portENTER_CRITICAL(&evictMux);
  evicted.pending = true;
  evicted.none = !a;
  if (a) { memcpy(evicted.val, a->val, 6); evicted.type = a->type; }
  evicted.rc = rc;
  portEXIT_CRITICAL(&evictMux);
}

void bleLogPending() {
  portENTER_CRITICAL(&evictMux);
  auto e = evicted;
  evicted.pending = false;
  portEXIT_CRITICAL(&evictMux);
  if (!e.pending) return;
  if (e.none) Log.println("[ble] bond store full, nothing but the scale to delete");
  else Log.printf("[ble] bond store full, deleted %s (rc %d)\n", fromBytes(e.type, e.val).toString().c_str(), e.rc);
}

const ble_addr_t* bleStorePeer(int objType, const ble_store_value* v) {
  if (!v) return nullptr;
  switch (objType) {
    case BLE_STORE_OBJ_TYPE_OUR_SEC:
    case BLE_STORE_OBJ_TYPE_PEER_SEC:  return &v->sec.peer_addr;
    case BLE_STORE_OBJ_TYPE_CCCD:      return &v->cccd.peer_addr;
    case BLE_STORE_OBJ_TYPE_CSFC:      return &v->csfc.peer_addr;
    case BLE_STORE_OBJ_TYPE_PEER_ADDR: return &v->rpa_rec.peer_addr;
    default:                           return nullptr;
  }
}

class BondKeeper : public NimBLEDeviceCallbacks {
  int onStoreStatus(ble_store_status_event* e, void* arg) override {
    if (e->event_code != BLE_STORE_EVENT_OVERFLOW) return ble_store_util_status_rr(e, arg);
    switch (e->overflow.obj_type) {
      case BLE_STORE_OBJ_TYPE_OUR_SEC:
      case BLE_STORE_OBJ_TYPE_PEER_SEC:
      case BLE_STORE_OBJ_TYPE_PEER_ADDR:
      case BLE_STORE_OBJ_TYPE_CCCD:
      case BLE_STORE_OBJ_TYPE_CSFC: break;
      default: return ble_store_util_status_rr(e, arg);
    }
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
    int n = 0;
    int rc = ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS));
    if (rc != 0) return rc;
    uint8_t vals[MYNEWT_VAL(BLE_STORE_MAX_BONDS)][6];
    for (int i = 0; i < n; i++) memcpy(vals[i], peers[i].val, 6);
    uint8_t s[6];
    bool known = scaleCopy(s);
    const ble_addr_t* in = bleStorePeer(e->overflow.obj_type, e->overflow.value);
    int victim = blebonds::bondToDelete(vals, n, known ? s : nullptr, in ? in->val : nullptr);
    if (victim < 0) {
      recordEviction(nullptr, BLE_HS_ENOMEM);
      return BLE_HS_ENOMEM;
    }
    rc = ble_gap_unpair(&peers[victim]);
    // ble_gap_unpair refuses a peer with an IRK while scanning or advertising (the scale
    // search scans for hours); deleting the store records alone still frees the slot.
    if (rc == BLE_HS_EBUSY) rc = ble_store_util_delete_peer(&peers[victim]);
    recordEviction(&peers[victim], rc);
    return rc;
  }
};

static BondKeeper bondKeeper;

void bleBegin() {
  if (started.load(std::memory_order_acquire)) return;
  xSemaphoreTake(beginLock, portMAX_DELAY);
  if (!started.load(std::memory_order_relaxed)) {
    // ESP-IDF coexistence refuses Bluetooth with Wi-Fi sleep off
    WiFi.setSleep(true);
    NimBLEDevice::setDeviceCallbacks(&bondKeeper);
    NimBLEDevice::init("Discreet");
    NimBLEDevice::setMTU(247);
    NimBLEDevice::setSecurityAuth(true, false, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
    loadScaleAddress();
    if (bluetoothOnlyEnabled()) bleLinkRegister();
    started.store(true, std::memory_order_release);
    Log.printf("[ble] started, %d bond(s)\n", NimBLEDevice::getNumBonds());
  }
  xSemaphoreGive(beginLock);
}

bool bleStarted() { return started.load(std::memory_order_acquire); }
