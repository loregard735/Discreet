#include "Profiles.h"

#include "BleLink.h"
#include "ConfigFile.h"
#include "Heater.h"
#include "ProfileStore.h"
#include "Pump.h"
#include "Replay.h"
#include "Shot.h"
#include "ShotBoost.h"
#include "WebLog.h"

prof::Profile activeProfile;
bool profileOn = false;
char activeProfileId[9] = "";
String profileIdFromConfig;
String profileNameFromOldConfig;
prof::Runner profileRunner;
prof::PumpCtl profilePump;
prof::FlowMeter profileFlow;

bool manualOn = false;
float manualBar = 9;
static bool manualWanted = false;
static unsigned long manualAskedMs = 0;

static unsigned long lastProfileTick = 0;

String selectProfile(const String &id) {
  if (!id.length()) {
    profileOn = false;
    activeProfileId[0] = '\0';
    bumpChangeCounter();
    Log.println("[profile] classic recipe");
    return "";
  }
  std::unique_ptr<prof::Profile> p(new (std::nothrow) prof::Profile);
  if (!p) {
    Log.printf("[profile] %s not loaded: out of memory\n", id.c_str());
    return "out of memory";
  }
  String err = profstore::load(id.c_str(), *p);
  if (err.length()) {
    Log.printf("[profile] %s not loaded: %s\n", id.c_str(), err.c_str());
    return err;
  }
  useProfile(id.c_str(), *p);
  return "";
}

void useProfile(const char *id, const prof::Profile &p) {
  activeProfile = p;
  strlcpy(activeProfileId, id, sizeof(activeProfileId));
  profileOn = true;
  bumpChangeCounter();
  Log.printf("[profile] '%s' (%s): %d phases, target %s\n", activeProfile.name, activeProfileId, activeProfile.nPhases,
             isnan(activeProfile.targetWeight) ? "from the brew screen" : String(activeProfile.targetWeight, 1).c_str());
}

void profilesBegin() {
  profstore::migrate();
  if (profileIdFromConfig.length()) {
    selectProfile(profileIdFromConfig);
  } else if (profileNameFromOldConfig.length()) {
    char id[profstore::ID_LEN + 1];
    if (profstore::findByName(profileNameFromOldConfig.c_str(), id)) selectProfile(id);
    else Log.printf("[profile] '%s' from config.json not found\n", profileNameFromOldConfig.c_str());
    recipeChanged();
  }
  manualBar = constrain((float)pressuresetpoint, 0.0f, MANUAL_MAX_BAR);
}

void manualRequest(bool on) {
  manualWanted = on;
  manualAskedMs = millis();
  manualLoop();
}

void manualLoop() {
  if (acDetected) return;
  bool on = manualWanted && millis() - manualAskedMs < MANUAL_LEASE_MS;
  if (on == manualOn) return;
  manualOn = on;
  bumpChangeCounter();
  Log.printf("[manual] %s\n", on ? "on" : "off");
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

static float pumpPressureTarget(bool fromOtherTask) {
  if (!shotPumpRunning()) return NAN;
  if (replayMode() == REPLAY_MANUAL) {
    uint32_t t = millis() - acDetectedTime;
    return fromOtherTask ? replayTrace().peekTargetAt(t) : replayTrace().targetAt(t);
  }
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

float shotPumpPressureTarget() { return pumpPressureTarget(false); }

float livePumpPressureTarget() { return pumpPressureTarget(true); }

float shotSecsToExtraction() {
  if (!shotPumpRunning()) return NAN;
  uint32_t shotMs = millis() - acDetectedTime;
  if (runsManual()) return shotPumpPressureTarget() > boost::EXTRACTION_BAR ? 0 : NAN;
  if (runsProfile()) {
    if (profileRunner.ended()) return NAN;
    return boost::secsToExtraction(runningProfile(), profileRunner.phase(), profileRunner.phaseSecs(shotMs), shotMs / 1000.0f);
  }
  ClassicRecipe c = shotClassicRecipe();
  return max(0.0f, c.preinfusion + c.bloom - shotMs / 1000.0f);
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
