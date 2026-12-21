#pragma once

#include <Arduino.h>

#include "ProfileEngine.h"

extern prof::Profile activeProfile;
extern bool profileOn;
extern String profileNameFromConfig;
extern prof::Runner profileRunner;
extern prof::PumpCtl profilePump;
extern prof::FlowMeter profileFlow;

extern bool manualOn;
extern float manualBar;
constexpr float MANUAL_MAX_BAR = 9;

String selectProfile(const String &name);

void profilesBegin();

double shotTarget();

float shotPressureTarget();

void profileShotStart(float cupWeight);
bool profileShotStepUntilLastPhase(float cupWeight);
