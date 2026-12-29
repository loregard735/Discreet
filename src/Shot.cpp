#include "Shot.h"

#include <Arduino.h>

#include "BleScale.h"
#include "LeverOffSinceBoot.h"
#include "LoadCell.h"
#include "Heater.h"
#include "Pins.h"
#include "Profiles.h"
#include "Pump.h"
#include "Replay.h"
#include "Steam.h"
#include "WebLog.h"
#include "WeightArm.h"

int pressuresetpoint = 9;
int PrePressureSetpoint = 3;
int preinftime = 8;
int bloomtime = 0;
double targetWeight = 36;
double weightOffset = 4;

bool weightStopOn = true;
bool PIDonly = false;

bool acDetected = false;
unsigned long acDetectedTime = 0;
unsigned long shotElapsedMs = 0;
int shotSeconds = 0;
WeightSource weightSource = WEIGHT_NONE;

ShotRecorder shotRec;

static const bool RELAY_ON = HIGH;
static const unsigned long PUMP_OFF_TO_VALVE_MS = 100;
static const unsigned long LAST_DRIPS_MS = 3000;
static bool relayState = false;
static unsigned long weightReachedTime = 0;

static WeightArm weightArm;
static uint32_t tareAcksAtStart = 0;
static bool weightReached = false;
static prof::FlowMeter cupFlowMeter;
static float cupFlow = NAN;
static bool recordingOver = false;
static bool recordingSaved = false;

static LeverOffSinceBoot leverOffSinceBoot;
static bool leverOnAtBootLogged = false;
static bool shotStarted = false;
static bool pumpPowerSetPreinf = false;
static bool pumpPowerSetExtraction = false;
static int offcount = 0;

static void stopPump() {
  weightReached = true;
  weightReachedTime = millis();
  shotRec.pumpStopped(weightReachedTime - acDetectedTime);
  pumppower = 0;
  pump.setBrightness(pumppower);
}

static void endRecording() {
  if (recordingOver) return;
  recordingSaved = shotRec.finish(millis() - acDetectedTime);
  recordingOver = true;
}

static float armedCupWeight() {
  if (!weightArm.armed()) return NAN;
  if (weightSource == WEIGHT_BLE_SCALE && scaleConnected) return weightArm.cupWeight(scaleWeight);
  if (weightSource == WEIGHT_LOAD_CELL && loadCellValid) return weightArm.cupWeight(loadCellWeight);
  return NAN;
}

ClassicRecipe shotClassicRecipe() {
  if (replayMode() == REPLAY_NONE) return {preinftime, PrePressureSetpoint, bloomtime, pressuresetpoint};
  const ShotRecipe &r = replayRecipe();
  return {r.preinfusion, r.prePressure, r.bloom, r.pressure};
}

bool shotPumpRunning() { return acDetected && !weightReached; }

float shotCupFlowGPerS() { return shotPumpRunning() ? cupFlow : NAN; }

bool shotRecording() { return acDetected && !recordingOver; }

void valveRelayBegin() {
  digitalWrite(RELAY_PIN, !RELAY_ON);
  pinMode(RELAY_PIN, OUTPUT);
}

void shotLoop() {
  bool leverAllowsShot = leverOffSinceBoot.allowsShot(digitalRead(zeroCrossPin));
  if (leverOffSinceBoot.leverWasOnAtBoot() && !leverOnAtBootLogged) {
    leverOnAtBootLogged = true;
    Log.println("[shot] lever on at boot: no shot until it is switched off");
  }
  if (leverAllowsShot && !acDetected && !PIDonly && !inSteamMode() && !steamLeverHeld) {
    acDetectedTime = millis();
    acDetected = true;
  }


  if (acDetected) {

    // Run once at shot start
    if (!shotStarted) {
      shotStarted = true;
      cupFlowMeter.reset();
      cupFlow = NAN;
      tareRequested = true;
      loadCellTareRequested = true;
      replayShotStarted();
      if (replayMode() == REPLAY_NONE) preinftime = (bloomtime > 0 && preinftime < 5) ? 8 : preinftime;
      weightSource = (bleScaleOn && scaleConnected) ? WEIGHT_BLE_SCALE : (loadCellValid ? WEIGHT_LOAD_CELL : WEIGHT_NONE);
      tareAcksAtStart = scaleTareAcks;
      weightArm.start(millis(), weightSource == WEIGHT_BLE_SCALE ? (float)scaleWeight : (float)loadCellWeight);
      if (replayMode() != REPLAY_NONE) {
        shotRec.start(replayRecipe(), shotProfile(), nullptr);
      } else {
        ShotRecipe r{(float)(setpoint - offset), pressuresetpoint, preinftime, PrePressureSetpoint,
                     bloomtime, (float)shotTarget(), (float)weightOffset};
        r.replayOf = NOT_A_REPLAY;
        if (manualOn) strlcpy(r.profile, "Manual", sizeof(r.profile));
        else if (profileOn) strlcpy(r.profile, activeProfile.name, sizeof(r.profile));
        shotRec.start(r, shotProfile(), shotProfile() ? activeProfileId : nullptr);
      }
      if (shotUsesProfileEngine()) profileShotStart(armedCupWeight());
    }

    {
      float w = weightSource == WEIGHT_BLE_SCALE ? (scaleConnected ? weightArm.cupWeight(scaleWeight) : NAN)
              : weightSource == WEIGHT_LOAD_CELL ? (loadCellValid ? weightArm.cupWeight(loadCellWeight) : NAN) : NAN;
      shotRec.sample(millis() - acDetectedTime, w, currentPressure,
                     probeFault ? NAN : (float)(input - offset), pumppower,
                     shotPumpPressureTarget(), heaterPower255);
    }


    if (!weightReached) { //only run shot lodgic when weight is not reached.

      // Calculate shot time
      shotElapsedMs = millis() - acDetectedTime;
      shotSeconds = shotElapsedMs / 1000;

      if (weightSource != WEIGHT_NONE) {
        bool tared;
        if (weightSource == WEIGHT_BLE_SCALE) {
          weightArm.observe(scaleWeight);
          tared = scaleConnected && scaleTareAcks != tareAcksAtStart && scaleReadings - scaleReadingsAtAck >= 2;
        } else {
          weightArm.observe(loadCellWeight);
          tared = loadCellValid && !loadCellTareRequested;
        }
        switch (weightArm.update(millis(), tared)) {
          case WeightArm::RESEND_TARE:
            Log.println("Weight stop: no tare confirmation yet, sending the tare again");
            tareRequested = true;
            loadCellTareRequested = true;
            break;
          case WeightArm::JUST_ARMED:
            Log.printf("Weight stop armed: tare confirmed after %lu ms, %.1f g carried over\n",
                       (unsigned long)weightArm.armedAfter(), weightArm.carried());
            shotRec.weightStopArmed(weightArm.armedAfter());
            break;
          case WeightArm::JUST_FAILED:
            Log.printf("Weight stop OFF for this shot: no tare confirmation in %lu ms\n",
                       (unsigned long)WeightArm::GIVE_UP_MS);
            break;
          default:
            break;
        }
      }

      cupFlow = cupFlowMeter.update(millis(), armedCupWeight());

      const ClassicRecipe c = shotClassicRecipe();
      if (shotUsesProfileEngine()) {
        if (profileShotStepUntilLastPhase(armedCupWeight())) stopPump();
      }

      // --- PRE-INFUSION ---
      else if (c.preinfusion > 0 && shotSeconds < c.preinfusion) {
      if (currentPressure <= c.prePressure - 1) {
        pumppower = 255;
        pump.setBrightness(pumppower);
        pumpPowerSetPreinf = false;
      }
      else if (!pumpPowerSetPreinf) {
         PressureTarget = c.prePressure;
         pumppower = basePumpPowerForSetpoint(PressureTarget);
         pump.setBrightness(pumppower);
         pumpPowerSetPreinf = true;  // prevents running again
         SetPump();
      }
      else SetPump();
      }

      // --- BLOOM ---
      else if (c.bloom > 0 && shotSeconds < c.preinfusion + c.bloom) {
      pumppower = 0;
      pump.setBrightness(pumppower);
      }

      // --- EXTRACTION ---
      else {
      if (currentPressure < c.pressure - 2) {
        pumppower = 255;
        pump.setBrightness(pumppower);
        pumpPowerSetExtraction = false;
      }
      else if (!pumpPowerSetExtraction) {
         PressureTarget = c.pressure;
         pumppower = basePumpPowerForSetpoint(PressureTarget); // runs once
         pump.setBrightness(pumppower);
         pumpPowerSetExtraction = true;  // prevents it running again
         SetPump();
      }
      else SetPump();
      }

      float activeWeight = weightArm.cupWeight((weightSource == WEIGHT_BLE_SCALE) ? scaleWeight : loadCellWeight);
      if (!weightReached && weightStopOn && weightArm.armed() &&
          (weightSource == WEIGHT_BLE_SCALE || (weightSource == WEIGHT_LOAD_CELL && loadCellValid)) &&
          shotElapsedMs > 1500 && activeWeight >= shotTarget() - shotWeightOffset()) {
        stopPump();
      }

    }

    // Fire the valve a short time after the pump stops
    if (weightReached && !relayState && millis() - weightReachedTime >= PUMP_OFF_TO_VALVE_MS) {
      relayState = true;
      digitalWrite(RELAY_PIN, RELAY_ON);
    }
    if (relayState && millis() - weightReachedTime >= LAST_DRIPS_MS) endRecording();

    // AC Turned off
    if (digitalRead(zeroCrossPin) == HIGH) offcount++;
    else offcount = 0;

    if (offcount >= LeverOffSinceBoot::OFF_READS) {
      endRecording();
      acDetected = false;
      recordingOver = false;
      shotStarted = false;
      pumpPowerSetPreinf = false;
      pumpPowerSetExtraction = false;
      offcount = 0;
      weightReached = false;
      relayState = false;                    // <-- add
      digitalWrite(RELAY_PIN, !RELAY_ON);    // <-- add
      replayShotEnded(recordingSaved);
    }
  }
}
