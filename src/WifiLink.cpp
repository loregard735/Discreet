#include "WifiLink.h"

#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include "Beacon.h"
#include "Buzzer.h"
#include "MdnsAnnounce.h"
#include "Pins.h"
#include "Routes.h"
#include "Shot.h"
#include "WebLog.h"

String ssid;
String password;

static bool wifiUp = false;
static const unsigned long MDNS_ANNOUNCE_MS = MDNS_TTL_S * 1000UL / 4;
static const unsigned long BEACON_MS = 2000;
static const unsigned long PAGE_GONE_MS = 5000;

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
  return !acDetected && millis() - lastPagePollAt >= PAGE_GONE_MS;
}

// startWiFi() tries once, at boot. If that fails (router slow to come up after a
// power cut) or the link drops later, keep retrying from loop() without blocking it.
void wifiKeepAlive() {
  static unsigned long lastTry = 0;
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
  // loop() is blocked while the image arrives, so runPID() cannot switch the SSR off.
  ArduinoOTA.onStart([]() {
    disableLoopWDT();
    digitalWrite(SSR_PIN, LOW);
    Log.println("[ota] update started, heater off");
  });
  ArduinoOTA.onError([](ota_error_t) { enableLoopWDT(); });
  ArduinoOTA.begin(); // Start OTA service
}
