#include "Shot.h"

#include <Arduino.h>

#include "BleScale.h"
#include "LeverOffSinceBoot.h"
#include "LoadCell.h"
#include "Heater.h"
#include "Pins.h"
#include "Pump.h"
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
unsigned long elapsedTime = 0;
int actime = 0;
int weightSource = 0;

ShotRecorder shotRec;

static const bool RELAY_ON = HIGH;
static const unsigned long VALVE_DELAY_MS = 100;
static bool relayState = false;
static unsigned long weightReachedTime = 0;

static WeightArm weightArm;
static uint32_t tareAcksAtStart = 0;
static bool weightReached = false;

static LeverOffSinceBoot leverOffSinceBoot;
static bool leverOnAtBootLogged = false;
static bool shotStarted = false;
static bool pumpPowerSetPreinf = false;
static bool pumpPowerSetExtraction = false;
static int offcount = 0;

void valveRelayBegin() {
  digitalWrite(RELAY_PIN, !RELAY_ON);
  pinMode(RELAY_PIN, OUTPUT);
}

void shotLoop() {
  bool leverAllowsShot = leverOffSinceBoot.allowsShot(digitalRead(syncPin));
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
      tareRequested = true;
      loadCellTareRequested = true;
      preinftime = (bloomtime > 0 && preinftime < 5) ? 8 : preinftime;
      weightSource = (bleScaleOn && scaleConnected) ? 1 : (loadCellValid ? 2 : 0);
      tareAcksAtStart = scaleTareAcks;
      weightArm.start(millis(), weightSource == 1 ? (float)scaleWeight : (float)loadCellWeight);
      shotRec.start({(float)(setpoint - offset), pressuresetpoint, preinftime, PrePressureSetpoint,
                     bloomtime, (float)targetWeight, (float)weightOffset});
    }

    // Extraction history: until the lever is switched off, drips after the pump included
    {
      float w = weightSource == 1 ? (scaleConnected ? weightArm.cupWeight(scaleWeight) : NAN)
              : weightSource == 2 ? (loadCellValid ? weightArm.cupWeight(loadCellWeight) : NAN) : NAN;
      shotRec.sample(millis() - acDetectedTime, w, currentPressure,
                     probeFault ? NAN : (float)(input - offset), pumppower);
    }


    if (!weightReached) { //only run shot lodgic when weight is not reached.

      // Calculate shot time
      elapsedTime = millis() - acDetectedTime;
      actime = elapsedTime / 1000;

      if (weightSource != 0) {
        bool tared;
        if (weightSource == 1) {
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

      // --- PRE-INFUSION ---
      if (preinftime > 0 && actime < preinftime) {
      if (currentPressure <= PrePressureSetpoint - 1) {
        pumppower = 255;
        light.setBrightness(pumppower);
        pumpPowerSetPreinf = false;
      }
      else if (!pumpPowerSetPreinf) {
         PressureTarget = PrePressureSetpoint;
         pumppower = basePumpPowerForSetpoint(PressureTarget);
         light.setBrightness(pumppower);
         pumpPowerSetPreinf = true;  // prevents running again
         SetPump();
      }
      else SetPump();
      }

      // --- BLOOM ---
      else if (bloomtime > 0 && actime < preinftime + bloomtime) {
      pumppower = 0;
      light.setBrightness(pumppower);
      }

      // --- EXTRACTION ---
      else {
      if (currentPressure < pressuresetpoint - 2) {
        pumppower = 255;
        light.setBrightness(pumppower);
        pumpPowerSetExtraction = false;
      }
      else if (!pumpPowerSetExtraction) {
         PressureTarget = pressuresetpoint;
         pumppower = basePumpPowerForSetpoint(PressureTarget); // runs once
         light.setBrightness(pumppower);
         pumpPowerSetExtraction = true;  // prevents it running again
         SetPump();
      }
      else SetPump();
      }

      float activeWeight = weightArm.cupWeight((weightSource == 1) ? scaleWeight : loadCellWeight);
            if (weightStopOn && weightArm.armed() && (weightSource == 1 || (weightSource == 2 && loadCellValid)) && elapsedTime > 1500 && activeWeight >= targetWeight - weightOffset) {
        weightReached = true;
        weightReachedTime = millis();   // <-- add
        shotRec.pumpStopped(weightReachedTime - acDetectedTime);
        pumppower = 0;
        light.setBrightness(pumppower);
      }

    }

    // Fire the valve a short time after the pump stops
    if (weightReached && !relayState && millis() - weightReachedTime >= VALVE_DELAY_MS) {
      relayState = true;
      digitalWrite(RELAY_PIN, RELAY_ON);
    }

    // AC Turned off
    if (digitalRead(syncPin) == HIGH) offcount++;
    else offcount = 0;

    if (offcount >= LeverOffSinceBoot::OFF_READS) {
      shotRec.finish(millis() - acDetectedTime);
      acDetected = false;
      shotStarted = false;
      pumpPowerSetPreinf = false;
      pumpPowerSetExtraction = false;
      offcount = 0;
      weightReached = false;
      relayState = false;                    // <-- add
      digitalWrite(RELAY_PIN, !RELAY_ON);    // <-- add
    }
  }
}
