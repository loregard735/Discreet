#pragma once

#include "ShotLog.h"

extern int pressuresetpoint;
extern int PrePressureSetpoint;
extern int preinftime;
extern int bloomtime;
extern double targetWeight;   // g in the cup at the end of the shot
extern double weightOffset;   // g of residual flow after the pump stops
constexpr double TARGET_WEIGHT_MAX = 300;

extern bool weightStopOn;
extern bool PIDonly;

extern bool acDetected;
extern unsigned long acDetectedTime;
extern unsigned long shotElapsedMs;
extern int shotSeconds;
enum WeightSource { WEIGHT_NONE = 0, WEIGHT_BLE_SCALE = 1, WEIGHT_LOAD_CELL = 2 };
extern WeightSource weightSource;

extern ShotRecorder shotRec;

struct ClassicRecipe {
  int preinfusion, prePressure, bloom, pressure;
};
// The classic recipe of the shot running now: a replay's, else the brew screen's
ClassicRecipe shotClassicRecipe();

void valveRelayBegin();   // first thing at boot: valve closed
void shotLoop();
void shotEnd();
bool shotPumpRunning();
bool shotRecording();
float shotCupFlowGPerS();
