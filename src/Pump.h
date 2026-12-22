#pragma once

#include <dimmable_light.h>

#include "HttpTask.h"

class PumpDimmer : private DimmableLight {
 public:
  explicit PumpDimmer(int pin) : DimmableLight(pin) {}
  void setBrightness(uint8_t bri) { DimmableLight::setBrightness(otaActive ? 0 : bri); }
  using DimmableLight::getBrightness;
};

extern int PressureTarget;
extern int pumppower;
extern double currentPressure;
extern int pressureRaw;
extern int pressureRawAvg;
extern PumpDimmer pump;

int basePumpPowerForSetpoint(double Pumpsetpoint);
void SetPump();
void GetPressure();
