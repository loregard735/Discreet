#pragma once

#include <Arduino.h>

extern String ssid;
extern String password;

void startWiFi();
void startMDNS();
void wifiKeepAlive();
void otaBegin();

extern int bluetoothOnlyAfterS;
bool bluetoothOnlyEnabled();
unsigned long bluetoothSwitchMs();
bool phoneBluetoothStarted();

unsigned long scaleSearchStartMs();

// Call from the http task only: it owns the WebServer, OTA and Wi-Fi.
void wifiWindowLoop();

void requestWifiExtend();

bool wifiWindowClosed();

constexpr long kWifiOffNever = -1;
long wifiOffInS();
