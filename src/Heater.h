#pragma once

#include <PID_v1.h>

extern double setpoint, input, output, setpointBoot;
extern double steamSetpoint;
extern double Kp, Ki, Kd;
extern double shotBoostC;
extern int shotBoostSecs;
extern int shotBoostLeadSecs;
extern double pidTarget;
extern PID myPID;
extern int offset;        // probe offset: ask for 100 and the water gets 100 - offset
extern bool probeFault;   // true while the thermocouple reading is rejected

void heaterBegin();       // thermocouple pins and PID settings, after config.json is read
void runPID();
