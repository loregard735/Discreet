#pragma once

#include <Arduino.h>

extern volatile bool steamMode;
extern bool steamLeverHeld;   // pump switch on in steam mode: no shot until it goes off
extern String brewTemp;

bool inSteamMode();
void steam();
void steamTest();

void steamTestCommand(int power, bool pulses, int onMs, int everyMs, int count);
int steamTestPowerNow();
