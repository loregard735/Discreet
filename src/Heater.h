#pragma once

#include <stdint.h>

#include <PID_v1.h>

extern double setpoint, input, output, setpointBoot;
extern double steamSetpoint;
extern double Kp, Ki, Kd;
constexpr double HEAT_PULSE_SECS_MAX = 10;
constexpr double HEAT_PULSE_LEAD_SECS_MAX = 30;
constexpr double HEAT_FLOW_PERCENT_MAX = 150;
extern double heatPulseStartSecs;
extern double heatPulseExtractionSecs;
extern double heatPulseLeadSecs;
extern double heatFlowPercent;
extern uint8_t heaterPower255;
extern double pidTarget;
extern PID myPID;
extern int offset;        // probe offset: ask for 100 and the water gets 100 - offset
extern bool probeFault;   // true while the thermocouple reading is rejected

void heaterBegin();       // thermocouple pins and PID settings, after config.json is read
void runPID();
