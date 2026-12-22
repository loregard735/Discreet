#include "Pump.h"

#include <Arduino.h>

#include "Pins.h"
#include "Shot.h"

// The dimmer library needs -DNETWORK_FREQ_FIXED_60HZ -DFILTER_INT_PERIOD as compiler flags
// (a #define here does not reach its .cpp). tools/firmware/build.mjs adds them.
#if !defined(NETWORK_FREQ_FIXED_60HZ) && !defined(NETWORK_FREQ_FIXED_50HZ) && !defined(NETWORK_FREQ_RUNTIME)
#warning "Dimmer built for the library default, 50 Hz: build with tools/firmware/build.mjs (60 Hz)"
#endif
#ifndef FILTER_INT_PERIOD
#warning "Dimmer built without FILTER_INT_PERIOD: spurious zero-cross pulses will upset pump control"
#endif

int PressureTarget = pressuresetpoint;
int pumppower = 0;
static int maxPressure = 12;
double currentPressure = 0;
int pressureRaw = 0;
int pressureRawAvg = 0;

static const int PRESS_INTERVAL_MS = 50;
static const unsigned long SHOT_PRESSURE_SETTLE_MS = 500;

static unsigned long DimlastUpdate = 0;
static unsigned long LastPressCall = 0;

PumpDimmer pump(thyristorPin);

void GetPressure(){
  if (otaActive && pump.getBrightness()) pump.setBrightness(0);

  if (acDetected && millis() - acDetectedTime < SHOT_PRESSURE_SETTLE_MS) {
    currentPressure = 0;
    return;
  }

  unsigned long n = millis();
  if (n - LastPressCall >= PRESS_INTERVAL_MS) {
    LastPressCall = n;
    pressureRaw = analogRead(pressurepin);
    long sum = 0;
    for (int i = 0; i < 16; i++) sum += analogRead(pressurepin);
    pressureRawAvg = sum / 16;
    currentPressure = round(pressureRawAvg * (maxPressure / 4095.0) * 100) / 100.0;
  }
}

int basePumpPowerForSetpoint(double Pumpsetpoint) {
  if (Pumpsetpoint <= 3) return 140;
  if (Pumpsetpoint <= 4) return 143;
  if (Pumpsetpoint <= 5) return 147;
  if (Pumpsetpoint <= 6) return 149;
  if (Pumpsetpoint <= 7) return 153;
  if (Pumpsetpoint <= 8) return 155;
  if (Pumpsetpoint <= 9) return 160;
  if (Pumpsetpoint <= 10) return 170;
  return 190;
}

void SetPump() {

  // Only update after boost every xxx ms
  if (millis() - DimlastUpdate > PRESS_INTERVAL_MS) {
    DimlastUpdate = millis();

    static int callCount = 0;
    callCount++;
    // Slow - adjust pump power every 50ms (per count)
    if (callCount >= 4) {
      callCount = 0;
      if (currentPressure < PressureTarget - 0.2) { pumppower = constrain(pumppower + 1, 120, 255); }
      else if (currentPressure > PressureTarget + 0.2) { pumppower = constrain(pumppower - 2, 120, 255); }
    }

    // Fast - cut pump if overpressure every 50ms
    if (currentPressure > PressureTarget + 0.3) {pump.setBrightness(0);}
    else {pump.setBrightness(pumppower);}

  }

}
