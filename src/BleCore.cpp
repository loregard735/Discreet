#include "BleCore.h"

#include <Preferences.h>
#include <WiFi.h>

#include "nimble/nimble/host/include/host/ble_hs.h"

#include "BleBonds.h"
#include "WebLog.h"

static bool started = false;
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

void bleRememberScale(const NimBLEAddress& addr) {
  if (addr.isNull()) return;
  uint8_t s[6];
  if (scaleCopy(s) && blebonds::sameAddr(s, addr.getVal()) && scaleType == addr.getType()) return;
  portENTER_CRITICAL(&scaleMux);
  memcpy(scaleVal, addr.getVal(), 6);
  scaleType = addr.getType();
  scaleKnown = true;
  portEXIT_CRITICAL(&scaleMux);
  Preferences prefs;
  if (prefs.begin("discreet", false)) {
    prefs.putString("scaleAddr", addr.toString().c_str());
    prefs.putUChar("scaleAddrType", addr.getType());
    prefs.end();
  }
  Log.printf("[ble] scale address saved: %s\n", addr.toString().c_str());
}

static void loadScaleAddress() {
  Preferences prefs;
  if (!prefs.begin("discreet", false)) return;
  bool hasKey = prefs.isKey("scaleAddr");
  String s = prefs.getString("scaleAddr", "");
  uint8_t type = prefs.getUChar("scaleAddrType", 0);
  prefs.end();
  if (!hasKey) {
    int n = NimBLEDevice::getNumBonds();
    NimBLEAddress newest = n > 0 ? NimBLEDevice::getBondedAddress(n - 1) : NimBLEAddress();
    if (newest.isNull()) {
      if (prefs.begin("discreet", false)) { prefs.putString("scaleAddr", ""); prefs.end(); }
    } else {
      bleRememberScale(newest);
    }
    return;
  }
  if (!s.length()) return;
  NimBLEAddress a(std::string(s.c_str()), type);
  if (a.isNull()) return;
  memcpy(scaleVal, a.getVal(), 6);
  scaleType = type;
  scaleKnown = true;
  Log.printf("[ble] scale address: %s\n", s.c_str());
}

static const ble_addr_t* incomingPeer(const ble_store_status_event* e) {
  const ble_store_value* v = e->overflow.value;
  if (!v) return nullptr;
  switch (e->overflow.obj_type) {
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
    const ble_addr_t* in = incomingPeer(e);
    int victim = blebonds::bondToDelete(vals, n, known ? s : nullptr, in ? in->val : nullptr);
    if (victim < 0) {
      Log.println("[ble] bond store full, nothing but the scale to delete");
      return BLE_HS_ENOMEM;
    }
    rc = ble_gap_unpair(&peers[victim]);
    // ble_gap_unpair refuses a peer with an IRK while scanning or advertising (the scale
    // search scans for hours); deleting the store records alone still frees the slot.
    if (rc == BLE_HS_EBUSY) rc = ble_store_util_delete_peer(&peers[victim]);
    Log.printf("[ble] bond store full, deleted %s (rc %d)\n",
               NimBLEAddress(peers[victim]).toString().c_str(), rc);
    return rc;
  }
};

static BondKeeper bondKeeper;

void bleBegin() {
  if (started) return;
  // ESP-IDF coexistence refuses Bluetooth with Wi-Fi sleep off
  WiFi.setSleep(true);
  NimBLEDevice::setDeviceCallbacks(&bondKeeper);
  NimBLEDevice::init("Discreet");
  NimBLEDevice::setMTU(247);
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  loadScaleAddress();
  started = true;
  Log.printf("[ble] started, %d bond(s)\n", NimBLEDevice::getNumBonds());
}

bool bleStarted() { return started; }
