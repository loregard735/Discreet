#pragma once

#include <Arduino.h>

extern volatile float scaleWeight;
extern volatile bool scaleConnected;
extern volatile bool tareRequested;
extern volatile int  scaleBattery;          // %, -1 = unknown
extern volatile uint32_t scaleReadings;
extern volatile uint32_t scaleTareAcks;
extern volatile uint32_t scaleReadingsAtAck;
extern char scaleDeviceName[32];

extern volatile bool bleScaleOn;

// With Bluetooth on, ESP-IDF needs Wi-Fi modem sleep, and the board then misses
// broadcasts: phones' address lookups and mDNS queries (bench, 2026-12-19: 20 of 20 ARP
// broadcasts answered before Bluetooth, 0 of 40 after it, scanning or not). So Bluetooth
// waits this long after boot unless someone asks for the scale on the web page, and the
// board announces itself (see Beacon.h).
#ifdef WIFI_WINDOW_TEST_MS
constexpr unsigned long WIFI_ONLY_MS = WIFI_WINDOW_TEST_MS;
#else
constexpr unsigned long WIFI_ONLY_MS = 10UL * 60 * 1000;
#endif
extern bool scaleBleStarted;
extern volatile bool scaleSearchRequested;

void scaleTask(void* param);
