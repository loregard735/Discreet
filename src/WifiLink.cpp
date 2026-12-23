#include "WifiLink.h"

#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include "BleCore.h"
#include "BleLink.h"
#include "BleScale.h"
#include "Beacon.h"
#include "BlePolicy.h"
#include "Buzzer.h"
#include "HttpTask.h"
#include "MdnsAnnounce.h"
#include "Pins.h"
#include "Routes.h"
#include "Shot.h"
#include "Storage.h"
#include "WebLog.h"
#include "WebUi.h"

String ssid;
String password;

int bluetoothOnlyAfterS = 0;

static bool wifiUp = false;
static unsigned long lastTry = 0;
static volatile bool wifiClosed = false;
static volatile bool restartRequested = false;
static volatile uint32_t restartRequestedAtMs = 0;
static volatile bool phoneStarted = false;
static volatile bool switchFailed = false;
static const unsigned long MDNS_ANNOUNCE_MS = MDNS_TTL_S * 1000UL / 4;
static const unsigned long BEACON_MS = 2000;
static const unsigned long PAGE_GONE_MS = 5000;
static const uint32_t REPLY_SENT_MS = 1500;

static void wifiOnConnected() {
  wifiUp = true;
  // Keep DHCP running: WiFi.config() with this same address releases the lease, and the
  // router then gives the board's IP to another device.
  Log.println("IP:  " + WiFi.localIP().toString());
  Log.println("GW:  " + WiFi.gatewayIP().toString());
  Log.println("DNS: " + WiFi.dnsIP().toString());
}

void startWiFi(){

  WiFi.setHostname("discreet");   // name in the router's device list; must come before mode()
  WiFi.setSleep(false);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());

  unsigned long t0 = millis();
  Log.println("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
   delay(500);
   Log.print(".");
  }

  if (WiFi.status() != WL_CONNECTED) {
    beepBuzzer(5,1000,200);
    Log.println("FAILED connecting to WiFi");
  } else {
    beepBuzzer(1,500,100);
    Log.println("WiFi Connected!");
    wifiOnConnected();
  }

}

void startMDNS() {
  if (MDNS.begin("discreet")) {
    MDNS.addService("http", "tcp", 80);
    Log.println("mDNS started - access at http://discreet.local");
  } else {
    Log.println("mDNS FAILED to start");
  }
}

static bool nobodyConnected() {
  return !acDetected && millis() - lastWifiPagePollAt >= PAGE_GONE_MS;
}

void wifiKeepAlive() {
  if (wifiClosed) return;
  static unsigned long lastAnnounce = 0;
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiUp) {
      Log.println("WiFi reconnected");
      wifiOnConnected();
      // After a reconnect the mDNS responder still answers direct queries but no
      // longer the multicast ones, so discreet.local stops resolving: restart it.
      MDNS.end();
      startMDNS();
    }
    if (millis() - lastAnnounce >= MDNS_ANNOUNCE_MS) {
      lastAnnounce = millis();
      mdnsAnnounce();
    }
    static unsigned long lastBeacon = 0;
    if (millis() - lastBeacon >= BEACON_MS && nobodyConnected()) {
      lastBeacon = millis();
      beaconSend();
    }
    return;
  }
  if (wifiUp) {
    wifiUp = false;
    lastTry = millis();   // give the core's own auto-reconnect a first go
    Log.println("WiFi lost");
  }
  if (millis() - lastTry < 15000) return;
  lastTry = millis();
  Log.println("WiFi: retrying");
  WiFi.disconnect();
  WiFi.begin(ssid.c_str(), password.c_str());
}

void otaBegin() {
  ArduinoOTA.setHostname("Discreet"); // Set a unique hostname
  ArduinoOTA.setPassword("discreet"); // Optional: Set a password for security
  ArduinoOTA.onStart([]() {
    otaActive = true;
    digitalWrite(SSR_PIN, LOW);
    Log.println("[ota] update started, heater and pump held off");
  });
  ArduinoOTA.onError([](ota_error_t e) {
    otaActive = false;
    Log.printf("[ota] update failed (error %u), heater and pump released\n", (unsigned)e);
  });
  ArduinoOTA.begin(); // Start OTA service
}

bool bluetoothOnlyEnabled() { return bluetoothOnlyAfterS > 0; }

unsigned long bluetoothSwitchMs() { return bluetoothOnlyEnabled() ? bluetoothOnlyAfterS * 1000UL : 0; }

unsigned long scaleSearchStartMs() { return blepolicy::scaleSearchStartMs(bluetoothOnlyAfterS, WIFI_ONLY_MS); }

bool wifiWindowClosed() { return wifiClosed; }

bool bluetoothSwitchInProgress() {
  return bluetoothOnlyEnabled() && millis() >= bluetoothSwitchMs() && !phoneStarted && !switchFailed;
}

bool wifiOpenAfterSwitch() { return switchFailed && !wifiClosed; }

void requestRestartIntoWifi() {
  restartRequestedAtMs = millis();
  restartRequested = true;
}

static uint32_t wifiLeftMs(uint32_t now) {
  uint32_t len = bluetoothSwitchMs();
  return now < len ? len - now : 0;
}

long wifiOffInS() {
  if (!bluetoothOnlyEnabled() || wifiClosed || switchFailed) return kWifiOffNever;
  return wifiLeftMs(millis()) / 1000;
}

static void resetWifiRetryTimer(uint32_t now) { lastTry = now; }

static void wifiReopen(uint32_t now) {
  wifiUp = false;
  resetWifiRetryTimer(now);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());
  server.begin();
  ArduinoOTA.begin();
  wifiClosed = false;
}

static void wifiClose() {
  wifiClosed = true;
  server.stop();
  ArduinoOTA.end();
  MDNS.end();
  WiFi.mode(WIFI_OFF);
}

static void restartToFreeBluetoothRamForWifi() {
  if (acDetected) {
    Log.println("[wifi] a shot started, Wi-Fi not turned on");
    return;
  }
  Log.println("[wifi] restarting with Wi-Fi on");
  SdLock noSdWriteCutShort;
  digitalWrite(SSR_PIN, LOW);
  ESP.restart();
}

void wifiWindowLoop() {
  if (!bluetoothOnlyEnabled()) return;
  uint32_t now = millis();
  if (switchFailed && bleLinkHasAdvertised() && !otaActive) {
    phoneStarted = true;
    switchFailed = false;
    Log.println("[wifi] Bluetooth for the phone started late: Wi-Fi off now");
    wifiClose();
    return;
  }
  if (restartRequested && phoneStarted && now - restartRequestedAtMs >= REPLY_SENT_MS) {
    restartRequested = false;
    restartToFreeBluetoothRamForWifi();
    return;
  }
  if (wifiClosed || switchFailed || otaActive || wifiLeftMs(now) > 0) return;
  // Only takes effect while Wi-Fi is up. Without it, esp_wifi_start() aborts once Bluetooth is on,
  // so turning Wi-Fi back on would reboot the board.
  WiFi.setSleep(true);
  // Wi-Fi and Bluetooth do not fit in RAM together while the phone link is being created.
  wifiClose();
  if (!bleBegin() || !bleLinkBegin()) {
    wifiReopen(now);
    switchFailed = true;
    Log.printf("[wifi] %d s after power-on: Bluetooth for the phone is not up, Wi-Fi back on until it is\n",
               bluetoothOnlyAfterS);
    return;
  }
  phoneStarted = true;
  Log.printf("[wifi] %d s after power-on: Wi-Fi off, Bluetooth for the phone on\n", bluetoothOnlyAfterS);
}
