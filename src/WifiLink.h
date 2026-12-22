#pragma once

#include <Arduino.h>

extern String ssid;
extern String password;

void startWiFi();
void startMDNS();
void wifiKeepAlive();
void otaBegin();

extern volatile bool wifiWindowOnly;

// Call from the http task only: it owns the WebServer, OTA and Wi-Fi.
void wifiWindowLoop();

// Safe from any task: the http task restarts the window (and Wi-Fi, if it was off).
void wifiExtendWindow();

bool wifiWindowClosed();

// Seconds until the window closes, or -1 when there is no window or Wi-Fi is already off.
long wifiOffInS();
