#pragma once
// One recorded shot's exact parameters, armed for the next shot only (POST /replay).
// RAM only: a reboot disarms. The brew screen's recipe, profile and manual mode are
// never touched; only the heater's setpoint follows the replay while it lasts.

#include <Arduino.h>

#include "ManualTrace.h"
#include "ProfileEngine.h"
#include "ShotLog.h"

enum ReplayMode { REPLAY_NONE, REPLAY_CLASSIC, REPLAY_PROFILE, REPLAY_MANUAL };

// Arming takes two steps so the JSON is parsed off loop():
// replayCancel() in loop(), then replayParse(body) on the request's task, which fills the
// replay's data (loop() reads it only while armed or running) and returns "" or what is
// wrong, then replayCommit() in loop() arms it. Requests are serialized, so only one
// parse runs at a time.
String replayParse(const char *body, size_t len);
void replayCommit();
void replayCancel();
bool replayArmed();
const char *replayLabel();

void replayShotStarted();
void replayShotEnded(bool saved);

// The PID target outside steam: the replay's while one is armed or running.
double brewSetpoint();

// REPLAY_NONE unless the shot running now is a replay
ReplayMode replayMode();
const ShotRecipe &replayRecipe();
prof::Profile &replayProfile();
ManualTrace &replayTrace();
