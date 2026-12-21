#include "Profiles.h"

#include "Heater.h"
#include "ProfileStore.h"
#include "Pump.h"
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

double shotTarget() {
  return profileOn && !manualOn && !isnan(activeProfile.targetWeight) ? activeProfile.targetWeight : targetWeight;
}

float shotPressureTarget() {
  return acDetected && (manualOn || profileOn) ? profilePump.pressureTarget() : (float)PressureTarget;
}

float shotPumpPressureTarget() {
  if (!shotPumpRunning()) return NAN;
  if (manualOn) return manualBar;
  if (profileOn) {
    int i = profileRunner.phase();
    if (profileRunner.ended() || i < 0 || activeProfile.phases[i].control != prof::CTRL_PRESSURE) return NAN;
    return profilePump.pressureTarget();
  }
  if (preinftime > 0 && shotSeconds < preinftime) return (float)PrePressureSetpoint;
  if (bloomtime > 0 && shotSeconds < preinftime + bloomtime) return NAN;
  return (float)pressuresetpoint;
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
  Log.printf("[profile] %.1f s: phase %d/%d '%s'\n", shotMs / 1000.0, i + 1, activeProfile.nPhases,
             activeProfile.phases[i].name);
  shotRec.phaseMark(shotMs, i);
}

void profileShotStart(float cupWeight) {
  profilePump.reset();
  profileFlow.reset();
  lastProfileTick = 0;
  if (manualOn) {
    Log.printf("[manual] shot starts at %.1f bar\n", manualBar);
    return;
  }
  prof::Sensors s = profileSensors(cupWeight);
  profileRunner.start(&activeProfile, shotTarget(), s);
  logPhase(s.shotMs);
}

bool profileShotStepUntilLastPhase(float cupWeight) {
  unsigned long now = millis();
  if (now - lastProfileTick < prof::PumpCtl::PERIOD_MS) return false;
  lastProfileTick = now;
  prof::Sensors s = profileSensors(cupWeight);
  prof::Command c{prof::CTRL_PRESSURE, manualBar, NAN, 0, false};
  if (!manualOn) {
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
