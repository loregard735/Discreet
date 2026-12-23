#pragma once

#include <Arduino.h>

#include "ProfileEngine.h"

extern prof::Profile activeProfile;
extern bool profileOn;
extern char activeProfileId[9];
extern String profileIdFromConfig;
extern String profileNameFromOldConfig;   // config.json without "profileId": the old "profile"
extern prof::Runner profileRunner;
extern prof::PumpCtl profilePump;
extern prof::FlowMeter profileFlow;

extern bool manualOn;
extern float manualBar;
constexpr float MANUAL_MAX_BAR = 9;

constexpr unsigned long MANUAL_LEASE_MS = 5000;
void manualRequest(bool on);
void manualLoop();

String selectProfile(const String &id);
void useProfile(const char *id, const prof::Profile &p);

void profilesBegin();

// The shot running now, or the next one: a replay's parameters, else the brew screen's.
bool shotUsesProfileEngine();
const prof::Profile *shotProfile();   // nullptr: no profile (classic or manual)
double shotTarget();
double shotWeightOffset();

float shotPressureTarget();

// NAN when the pump is not chasing a pressure (bloom, flow/power/pause phases, stopped).
float shotPumpPressureTarget();
// Same value, safe to read from another task: leaves the manual trace's search hint alone.
float livePumpPressureTarget();

// 0 while extracting; NAN when it cannot be told ahead, or the pump has stopped.
float shotSecsToExtraction();

void profileShotStart(float cupWeight);
bool profileShotStepUntilLastPhase(float cupWeight);
