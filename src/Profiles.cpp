#include "Profiles.h"

#include "Heater.h"
#include "ProfileStore.h"
#include "Pump.h"
#include "Replay.h"
#include "Shot.h"
#include "WebLog.h"

prof::Profile activeProfile;
bool profileOn = false;
String profileNameFromConfig;
prof::Runner profileRunner;
prof::PumpCtl profilePump;
prof::FlowMeter profileFlow;

bool manualOn = false;
float manualBar = 9;

static unsigned long lastProfileTick = 0;

String selectProfile(const String &name) {
  if (!name.length()) {
    profileOn = false;
    Log.println("[profile] classic recipe");
    return "";
  }
  static prof::Profile p;
  String err = profstore::load(name.c_str(), p);
  if (err.length()) {
    Log.printf("[profile] '%s' not loaded: %s\n", name.c_str(), err.c_str());
    return err;
  }
  activeProfile = p;
  profileOn = true;
  Log.printf("[profile] '%s': %d phases, target %s\n", activeProfile.name, activeProfile.nPhases,
             isnan(activeProfile.targetWeight) ? "from the brew screen" : String(activeProfile.targetWeight, 1).c_str());
  return "";
}

void profilesBegin() {
  if (profileNameFromConfig.length()) selectProfile(profileNameFromConfig);
  manualBar = constrain((float)pressuresetpoint, 0.0f, MANUAL_MAX_BAR);
}

static bool runsManual() {
  ReplayMode r = replayMode();
  return r == REPLAY_NONE ? manualOn : r == REPLAY_MANUAL;
}

static bool runsProfile() {
  ReplayMode r = replayMode();
  return r == REPLAY_NONE ? profileOn && !manualOn : r == REPLAY_PROFILE;
}

static prof::Profile &runningProfile() {
  return replayMode() == REPLAY_PROFILE ? replayProfile() : activeProfile;
}

bool shotUsesProfileEngine() { return runsManual() || runsProfile(); }

const prof::Profile *shotProfile() { return runsProfile() ? &runningProfile() : nullptr; }

double shotTarget() {
  if (replayMode() != REPLAY_NONE) return replayRecipe().targetWeight;
  return profileOn && !manualOn && !isnan(activeProfile.targetWeight) ? activeProfile.targetWeight : targetWeight;
}

double shotWeightOffset() {
  return replayMode() != REPLAY_NONE ? replayRecipe().weightOffset : weightOffset;
}

float shotPressureTarget() {
  return acDetected && shotUsesProfileEngine() ? profilePump.pressureTarget() : (float)PressureTarget;
}

float shotPumpPressureTarget() {
  if (!shotPumpRunning()) return NAN;
  if (replayMode() == REPLAY_MANUAL) return replayTrace().targetAt(millis() - acDetectedTime);
  if (runsManual()) return manualBar;
  if (runsProfile()) {
    int i = profileRunner.phase();
    if (profileRunner.ended() || i < 0 || runningProfile().phases[i].control != prof::CTRL_PRESSURE) return NAN;
    return profilePump.pressureTarget();
  }
  ClassicRecipe c = shotClassicRecipe();
  if (c.preinfusion > 0 && shotSeconds < c.preinfusion) return (float)c.prePressure;
  if (c.bloom > 0 && shotSeconds < c.preinfusion + c.bloom) return NAN;
  return (float)c.pressure;
}

static prof::Sensors profileSensors(float cupWeight) {
  unsigned long now = millis();
  prof::Sensors s;
  s.shotMs = now - acDetectedTime;
  s.pressure = currentPressure;
  s.weight = cupWeight;
  s.flow = profileFlow.update(now, cupWeight);
  s.temp = probeFault ? NAN : (float)(input - offset);
  s.powerPct = prof::PumpCtl::dimmerToPower(pumppower);
  return s;
}

static void logPhase(uint32_t shotMs) {
  int i = profileRunner.phase();
  const prof::Profile &p = runningProfile();
  Log.printf("[profile] %.1f s: phase %d/%d '%s'\n", shotMs / 1000.0, i + 1, p.nPhases, p.phases[i].name);
  shotRec.phaseMark(shotMs, i);
}

void profileShotStart(float cupWeight) {
  profilePump.reset();
  profileFlow.reset();
  lastProfileTick = 0;
  if (replayMode() == REPLAY_MANUAL) {
    Log.printf("[manual] replay curve: %u points, %.1f s\n", replayTrace().size(), replayTrace().endMs() / 1000.0);
    return;
  }
  if (runsManual()) {
    Log.printf("[manual] shot starts at %.1f bar\n", manualBar);
    return;
  }
  prof::Sensors s = profileSensors(cupWeight);
  profileRunner.start(&runningProfile(), shotTarget(), s);
  logPhase(s.shotMs);
}

bool profileShotStepUntilLastPhase(float cupWeight) {
  unsigned long now = millis();
  if (now - lastProfileTick < prof::PumpCtl::PERIOD_MS) return false;
  lastProfileTick = now;
  prof::Sensors s = profileSensors(cupWeight);
  prof::Command c{prof::CTRL_PRESSURE, manualBar, NAN, 0, false};
  if (replayMode() == REPLAY_MANUAL) {
    c.target = replayTrace().targetAt(s.shotMs);
    if (isnan(c.target)) {
      Log.printf("[manual] %.1f s: replay curve done, pump off\n", s.shotMs / 1000.0);
      return true;
    }
  } else if (!runsManual()) {
    c = profileRunner.update(s);
    if (profileRunner.ended()) {
      Log.printf("[profile] %.1f s: last phase done, pump off\n", s.shotMs / 1000.0);
      return true;
    }
    if (c.phaseChanged) logPhase(s.shotMs);
  }
  pumppower = profilePump.update(c, s);
  pump.setBrightness(pumppower);
  return false;
}
