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
extern unsigned long elapsedTime;
extern int actime;
extern int weightSource;

extern ShotRecorder shotRec;

void valveRelayBegin();   // first thing at boot: valve closed
void shotLoop();
