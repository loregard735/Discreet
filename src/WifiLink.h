#pragma once

#include <Arduino.h>

extern String ssid;
extern String password;

void startWiFi();
void startMDNS();
void wifiKeepAlive();
void otaBegin();
