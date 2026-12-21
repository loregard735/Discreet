#pragma once

#include <dimmable_light.h>

extern int PressureTarget;
extern int pumppower;
extern double currentPressure;
extern int pressureRaw;
extern int pressureRawAvg;
extern DimmableLight light;

int basePumpPowerForSetpoint(double Pumpsetpoint);
void SetPump();
void GetPressure();
