// ===== BLE Scale (Timemore "2025" protocol: Echo Dot / DOT, Basic 3, Espresso) =====
// Port of the protocol in github.com/loregard735/brewscale (docs/BLE_PROTOCOL.md),
// confirmed there on a TIMEMORE_Dot (TES017, fw v1.0.4).
//
// Frame (both directions): A5 5A | type | cmd | len (u16 BE) | payload | CRC16 (u16 BE)
//   type 0x02 = read (no payload), 0x03 = write; from the scale 0x01 = spontaneous
//   (weight ~10 Hz, battery), 0x02 = read reply, 0x03 = write ack (payload[0] == 1 → ok).
//   CRC-16/MODBUS over header + payload, stored big-endian. The DOT sends 00 00 there,
//   so incoming CRCs are not checked; outgoing frames always carry the real CRC.
//
// Connection: find the scale by manufacturer data (company 0xFFFF, byte 0 = 1
// "connectable", byte 1 = model code) → connect (MTU exchange) → subscribe FFF1 →
// wait 500 ms → read battery, model, unit, name → ready once the model (0x13) answers.

#include "BleScale.h"

#include <NimBLEDevice.h>

#include "BleCore.h"
#include "Buzzer.h"
#include "Shot.h"
#include "WifiLink.h"
#include "Steam.h"
#include "WebLog.h"

static NimBLEClient* scaleClient = nullptr;
static NimBLERemoteCharacteristic* scaleWriteChar = nullptr;
static NimBLEAdvertisedDevice* scaleTarget = nullptr;

volatile float scaleWeight = 0;
volatile bool scaleConnected = false;
volatile bool tareRequested = false;
volatile int  scaleBattery = -1;
volatile uint32_t scaleReadings = 0;
volatile uint32_t scaleTareAcks = 0;
volatile uint32_t scaleReadingsAtAck = 0;
char scaleDeviceName[32] = "";

volatile bool bleScaleOn = true;
bool scaleBleStarted = false;
volatile bool scaleSearchRequested = false;
TaskHandle_t scaleTaskHandle = nullptr;

static const uint8_t SC_CMD_WEIGHT = 0x01;
static const uint8_t SC_CMD_BATTERY = 0x05;
static const uint8_t SC_CMD_UNIT = 0x06;
static const uint8_t SC_CMD_NAME = 0x0C;
static const uint8_t SC_CMD_TARE = 0x0D;
static const uint8_t SC_CMD_FIRMWARE = 0x10;
static const uint8_t SC_CMD_MODEL = 0x13;

static const unsigned long SCALE_MODEL_TIMEOUT_MS = 3000;   // per try, two tries
static const unsigned long SCALE_WRITE_GAP_MS = 100;        // the scale dislikes write bursts
static const unsigned long SCALE_RETRY_DELAY_MS = 2000;     // after a drop or failed attempt

static volatile int  scaleUnitCode = 0;          // 0x06 reply: 1 → ÷100, anything else → ÷10
static volatile bool scaleModelAccepted = false;
static char scaleModelName[16] = "";             // "TES017" = DOT

static uint16_t scaleCrc16(const uint8_t* d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

// Builds a frame into `out` (needs len + 8 bytes); returns its size.
static size_t scaleFrame(uint8_t* out, uint8_t type, uint8_t cmd, const uint8_t* payload, uint16_t len) {
  out[0] = 0xA5; out[1] = 0x5A; out[2] = type; out[3] = cmd;
  out[4] = len >> 8; out[5] = len & 0xFF;
  if (len) memcpy(out + 6, payload, len);
  uint16_t crc = scaleCrc16(out, 6 + len);
  out[6 + len] = crc >> 8; out[7 + len] = crc & 0xFF;
  return len + 8;
}

static bool scaleSend(const uint8_t* frame, size_t n) {
  if (!scaleWriteChar) return false;
  bool ok = scaleWriteChar->writeValue(frame, n, scaleWriteChar->canWrite());
  vTaskDelay(pdMS_TO_TICKS(SCALE_WRITE_GAP_MS));
  return ok;
}

static bool scaleRead(uint8_t cmd) {
  uint8_t f[8];
  return scaleSend(f, scaleFrame(f, 0x02, cmd, nullptr, 0));
}

static bool scaleTare() {
  const uint8_t p[2] = {0, 0};
  uint8_t f[10];
  return scaleSend(f, scaleFrame(f, 0x03, SC_CMD_TARE, p, 2));   // A5 5A 03 0D 00 02 00 00 7B FC
}

static void scaleCopyText(char* dst, size_t cap, const uint8_t* p, size_t n) {
  size_t k = 0;
  for (size_t i = 0; i < n && k + 1 < cap; i++) if (p[i] > ' ' && p[i] < 0x7F) dst[k++] = p[i];
  dst[k] = '\0';
}

// Runs on the NimBLE host task (notify callback).
static void scaleHandleFrame(uint8_t type, uint8_t cmd, const uint8_t* p, uint16_t n) {
  if (type == 0x03) {   // write ack
    bool ok = n && p[0] == 1;
    Log.printf("Scale: ack cmd 0x%02X %s\n", cmd, ok ? "ok" : "FAILED");
    if (cmd == SC_CMD_TARE && ok) {
      scaleReadingsAtAck = scaleReadings;
      scaleTareAcks++;
    }
    return;
  }
  switch (cmd) {
    case SC_CMD_WEIGHT:
      if (n >= 8) {   // i32 BE weight, i16 BE flow, u16 BE timer, [u8 overload]
        int32_t raw = (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]);
        scaleWeight = raw / (scaleUnitCode == 1 ? 100.0f : 10.0f);
        scaleReadings++;
      }
      break;
    case SC_CMD_BATTERY:
      if (n >= 2) scaleBattery = p[1];
      break;
    case SC_CMD_UNIT:
      if (n >= 1) scaleUnitCode = p[0];
      break;
    case SC_CMD_NAME:
      scaleCopyText(scaleDeviceName, sizeof(scaleDeviceName), p, n);
      break;
    case SC_CMD_FIRMWARE: {
      char fw[16];
      scaleCopyText(fw, sizeof(fw), p, n);
      Log.printf("Scale: firmware %s\n", fw);
      break;
    }
    case SC_CMD_MODEL:
      scaleCopyText(scaleModelName, sizeof(scaleModelName), p, n);
      // TES08 is the legacy protocol, not supported
      scaleModelAccepted = scaleModelName[0] && strncmp(scaleModelName, "TES08", 5) != 0;
      break;
  }
}

// A notification may hold several frames, or part of one; keep the remainder.
static uint8_t scaleRx[512];
static size_t scaleRxLen = 0;

static void scaleNotify(NimBLERemoteCharacteristic* c, uint8_t* d, size_t len, bool isNotify) {
  if (scaleRxLen + len > sizeof(scaleRx)) scaleRxLen = 0;   // garbage, start over
  memcpy(scaleRx + scaleRxLen, d, len);
  scaleRxLen += len;

  size_t i = 0;
  while (true) {
    size_t s = i;
    while (s + 1 < scaleRxLen && !(scaleRx[s] == 0xA5 && scaleRx[s + 1] == 0x5A)) s++;
    if (s + 1 >= scaleRxLen) {   // no header: keep a trailing A5, it may start the next frame
      i = (scaleRxLen && scaleRx[scaleRxLen - 1] == 0xA5) ? scaleRxLen - 1 : scaleRxLen;
      break;
    }
    if (scaleRxLen - s < 6) { i = s; break; }
    uint16_t plen = ((uint16_t)scaleRx[s + 4] << 8) | scaleRx[s + 5];
    if (plen + 8 > sizeof(scaleRx)) { i = s + 2; continue; }
    if (scaleRxLen - s < (size_t)plen + 8) { i = s; break; }
    scaleHandleFrame(scaleRx[s + 2], scaleRx[s + 3], scaleRx + s + 6, plen);
    i = s + plen + 8;
  }
  if (i >= scaleRxLen) scaleRxLen = 0;
  else { memmove(scaleRx, scaleRx + i, scaleRxLen - i); scaleRxLen -= i; }
}

class ScaleScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    if (!bleScaleOn || inSteamMode() || scaleTarget || scaleConnected) return;
    if (!dev->isConnectable()) return;
    // A scale already bonded to this ESP32 may advertise without the Timemore data
    // (directed advertising to its bonded central), so its address alone is enough.
    bool match = bleIsScaleAddress(dev->getAddress()) && NimBLEDevice::isBonded(dev->getAddress());
    for (uint8_t k = 0; !match && k < dev->getManufacturerDataCount(); k++) {
      std::string m = dev->getManufacturerData(k);   // company ID (LE) + data
      if (m.size() < 4 || (uint8_t)m[0] != 0xFF || (uint8_t)m[1] != 0xFF) continue;
      uint8_t kind = m[2], model = m[3];
      // kind 2 "global": not paired with anyone, any central may connect (the
      //   brewscale app connects on it from its list);
      // kind 1 "connectable": paired, looking for its central.
      // While a scale is paired with a phone it stays silent to everyone else
      // (bench, 2026-12-13): unpair it from the phone first.
      match = (kind == 1 || kind == 2) && model >= 1 && model <= 3;   // 1 DOT, 2 Basic 3, 3 Espresso
    }
    if (!match) return;
    NimBLEDevice::getScan()->stop();
    scaleTarget = new NimBLEAdvertisedDevice(*dev);
  }
};

static bool connectScale(NimBLEAdvertisedDevice* dev) {
  Log.printf("Scale: connecting to %s (%s)\n", dev->getAddress().toString().c_str(),
             dev->haveName() ? dev->getName().c_str() : "no name");
  scaleClient = NimBLEDevice::createClient();
  if (!scaleClient->connect(dev)) {
    Log.printf("Scale: connect failed (error %d)\n", scaleClient->getLastError());
    return false;
  }   // also exchanges MTU
  NimBLERemoteService* svc = scaleClient->getService("FFF0");
  if (!svc) { Log.println("Scale: service FFF0 not found"); return false; }
  NimBLERemoteCharacteristic* notifyChar = svc->getCharacteristic("FFF1");
  scaleWriteChar = svc->getCharacteristic("FFF2");
  if (!notifyChar || !notifyChar->canNotify() || !scaleWriteChar) { Log.println("Scale: FFF1/FFF2 missing"); return false; }

  scaleRxLen = 0;
  scaleModelAccepted = false;
  scaleUnitCode = 0;
  scaleBattery = -1;
  scaleModelName[0] = scaleDeviceName[0] = '\0';
  // If the scale asks for pairing, NimBLE bonds (Just Works) and retries the CCCD write.
  if (!notifyChar->subscribe(true, scaleNotify)) { Log.println("Scale: subscribe failed"); return false; }

  vTaskDelay(pdMS_TO_TICKS(500));   // as the original app: 500 ms after notify is on
  for (int attempt = 0; attempt < 2 && !scaleModelAccepted; attempt++) {
    if (attempt == 0) {
      scaleRead(SC_CMD_BATTERY);
      scaleRead(SC_CMD_MODEL);
      scaleRead(SC_CMD_UNIT);       // weight divisor
      scaleRead(SC_CMD_NAME);
      scaleRead(SC_CMD_FIRMWARE);
    } else {
      scaleRead(SC_CMD_MODEL);
    }
    unsigned long t0 = millis();
    while (!scaleModelAccepted && millis() - t0 < SCALE_MODEL_TIMEOUT_MS && scaleClient->isConnected())
      vTaskDelay(pdMS_TO_TICKS(50));
  }
  if (!scaleModelAccepted) {
    Log.printf("Scale: no valid model reply (got '%s')\n", scaleModelName);
    return false;
  }
  Log.printf("Scale: ready, %s, battery %d%%, MTU %u, %s\n", scaleModelName, (int)scaleBattery,
             scaleClient->getMTU(), NimBLEDevice::isBonded(dev->getAddress()) ? "bonded" : "not bonded");
  bleRememberScale(scaleClient->getConnInfo().getIdAddress());
  return true;
}

static void scaleCleanup() {
  if (scaleClient) { NimBLEDevice::deleteClient(scaleClient); scaleClient = nullptr; }
  scaleWriteChar = nullptr;
  scaleConnected = false;
  scaleModelAccepted = false;
  scaleWeight = 0;
}

static bool startScaleBle() {
  Log.printf("Scale: starting search (%s)\n", scaleSearchRequested             ? "asked on the web page"
                                               : scaleSearchStartMs() < WIFI_ONLY_MS ? "Bluetooth switch time"
                                                                                     : "warm-up time over");
  if (!bleBegin()) return false;
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(new ScaleScanCallbacks());
  const uint16_t scanIntervalMs = 100;
  const uint16_t windowSharedWithPhoneMs = 30;
  scan->setInterval(scanIntervalMs);
  scan->setWindow(bluetoothOnlyEnabled() ? windowSharedWithPhoneMs : scanIntervalMs);
  scan->setActiveScan(true);
  // Duplicate filter off: otherwise each address is reported once per scan, and an
  // advert seen while busy (or the scale's "global" advert before the connectable
  // one) would hide every later one. Max results 0: report, don't keep a list that
  // would grow for hours with phones' random addresses.
  scan->setDuplicateFilter(0);
  scan->setMaxResults(0);
  scaleBleStarted = true;
  return true;
}

void scaleTask(void* param) {
  bool readyBeeped = false;
  for (;;) {
    bleLogPending();
    if (!readyBeeped && millis() >= WIFI_ONLY_MS) {
      readyBeeped = true;
      Log.println("Warm-up time over");
      if (!acDetected) beepBuzzer(1, 150, 0);
    }
    if (!scaleBleStarted) {
      tareRequested = false;
      if (bleFailed() || !bleScaleOn || inSteamMode() || bluetoothSwitchInProgress() || (millis() < scaleSearchStartMs() && !scaleSearchRequested)) {
        vTaskDelay(pdMS_TO_TICKS(200));
        continue;
      }
      if (!startScaleBle()) continue;
    }
    if (!bleScaleOn) {
      if (NimBLEDevice::getScan()->isScanning()) NimBLEDevice::getScan()->stop();
      if (scaleTarget) { delete scaleTarget; scaleTarget = nullptr; }
      if (scaleConnected || scaleClient) {
        Log.println("Scale: Bluetooth scale disabled in config");
        scaleCleanup();
      }
      tareRequested = false;
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (scaleTarget) {
      NimBLEAdvertisedDevice* dev = scaleTarget;
      if (connectScale(dev)) {
        scaleConnected = true;
      } else {
        scaleCleanup();
        vTaskDelay(pdMS_TO_TICKS(SCALE_RETRY_DELAY_MS));
      }
      delete dev;
      scaleTarget = nullptr;
    }
    else if (wifiOpenAfterSwitch()) {
      // The scan allocates on every advert; with Wi-Fi also on, a failed allocation reboots the board.
      if (NimBLEDevice::getScan()->isScanning()) {
        NimBLEDevice::getScan()->stop();
        Log.println("Scale: Wi-Fi on, search paused");
      }
    }
    else if (inSteamMode()) {
      if (NimBLEDevice::getScan()->isScanning()) {
        NimBLEDevice::getScan()->stop();
        Log.println("Scale: steam mode, search paused");
      }
    }
    else if (!scaleConnected && !NimBLEDevice::getScan()->isScanning()) {
      if (!NimBLEDevice::getScan()->start(0, false)) Log.println("Scale: scan start FAILED");
    }

    if (scaleConnected && (!scaleClient || !scaleClient->isConnected())) {
      Log.println("Scale: disconnected, searching again");
      scaleCleanup();
      vTaskDelay(pdMS_TO_TICKS(SCALE_RETRY_DELAY_MS));
    }

    if (tareRequested) {
      tareRequested = false;
      if (scaleConnected && !scaleTare()) Log.println("Scale: tare write failed");
    }
    vTaskDelay(pdMS_TO_TICKS(50));   // short, so the shot-start tare goes out quickly
  }
}
