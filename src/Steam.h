#pragma once

#include <Arduino.h>

extern volatile bool steamMode;
extern String brewTemp;

bool inSteamMode();
void setSteamMode(bool on);
bool shotBlockedUntilPumpSwitchOff();
bool steamWandOpen();
void steamSwitchLoop();
void steam();
void steamTest();

void steamTestCommand(int power, bool pulses, int onMs, int everyMs, int count);
int steamTestPowerNow();
