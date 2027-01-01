#include "Steam.h"

#include "BleLink.h"
#include "Buzzer.h"
#include "Heater.h"
#include "Pins.h"
#include "Pump.h"
#include "Replay.h"
#include "Shot.h"
#include "SteamSwitch.h"
#include "WebLog.h"

String brewTemp;
static bool steaming = false;
static bool ready = false;

static int steamTestPower = 0;
static unsigned long pulseOnMs = 0, pulseEveryMs = 0, pulseStart = 0;
static int pulseCount = 0;
static const unsigned long STEAM_LOG_MS = 100;
static const unsigned long STEAM_PUMP_MAX_MS = 60000;
static const unsigned long PUMP_SWITCH_ON_WINDOW_MS = 300;
static bool steamTestTimedOut = false;

static const int           STEAM_PULSE_POWER    = 130;
static const unsigned long STEAM_PULSE_ON_MS    = 50;
static const unsigned long STEAM_PULSE_EVERY_MS = 500;
static const float         STEAM_PULSE_POWER_STALL_BAR = 4.8;
static const float         STEAM_OPEN_BAR       = 1.8;
static const float         STEAM_READY_MARGIN_C = 5;
static const float         STEAM_G_PER_PULSE    = 0.2;
static const float         STEAM_WATER_CAP_G    = 80;
static SteamSwitch steamSwitch;
volatile bool steamMode = false;
bool inSteamMode() { return steamMode; }
bool shotBlockedUntilPumpSwitchOff() { return steamSwitch.heldInSteam(); }

bool steamWandOpen() { return inSteamMode() && !acDetected && ready && currentPressure < STEAM_OPEN_BAR; }

void setSteamMode(bool on) {
  setpoint = on ? steamSetpoint : brewSetpoint();
  if (steamMode != on) bumpChangeCounter();
  steamMode = on;
}

void steamSwitchLoop() {
  switch (steamSwitch.update(digitalRead(zeroCrossPin), millis(), inSteamMode() && !acDetected)) {
    case SteamSwitch::ENTER_STEAM:
      Log.println("[steam] pump switch on, off, on: steam mode");
      shotEnd();
      pump.setBrightness(0);
      setSteamMode(true);
      beepBuzzer(1, 400, 0);
      break;
    case SteamSwitch::LEAVE_STEAM:
      Log.println("[steam] pump switch off: back to brew");
      setSteamMode(false);
      beepBuzzer(2, 80, 80);
      break;
    default:
      break;
  }
}

constexpr int kPowerUnsent = -1;
static int powerToRemember(int power) { return otaActive ? kPowerUnsent : power; }

void steamTest() {
  static bool wasSteam = false;
  static unsigned long lastLow = 0, lastLog = 0, pumpOnSince = 0;
  static bool pumpOn = false;
  static int lastPower = kPowerUnsent;
  static bool capped = false;
  static unsigned long lastAutoPulse = 0;
  static int autoPulses = 0;

  unsigned long now = millis();
  if (digitalRead(zeroCrossPin) == LOW) lastLow = now;
  bool ac = now - lastLow < PUMP_SWITCH_ON_WINDOW_MS;

  bool steam = inSteamMode() && !acDetected;
  if (!steam) {
    if (wasSteam) { pump.setBrightness(0); Log.println("[steam] test off"); }
    wasSteam = false;
    ready = false;
    return;
  }
  if (!wasSteam) {
    Log.println("[steam] test on: ms,tempC,bar,raw,rawAvg16,ac,power,heater");
    wasSteam = true;
    pumpOn = false;
    lastPower = kPowerUnsent;
    steamTestTimedOut = false;
    ready = false;
    capped = false;
    autoPulses = 0;
  }

  if (!ready && input >= steamSetpoint - STEAM_READY_MARGIN_C) {
    ready = true;
    Log.println("[steam] ready: refill pulses on while the wand is open");
  }

  bool phaseOn = true;
  if (pulseCount > 0) {
    unsigned long dt = now - pulseStart;
    if (dt >= (unsigned long)pulseCount * pulseEveryMs) {
      Log.printf("[steam] %d pulses done\n", pulseCount);
      pulseCount = 0;
      steamTestPower = 0;
    }
    phaseOn = dt % pulseEveryMs < pulseOnMs;
  }
  bool manual = steamTestPower > 0;
  bool autoOn = false;
  if (!manual && ac && ready && !capped) {
    if (autoPulses * STEAM_G_PER_PULSE >= STEAM_WATER_CAP_G) {
      capped = true;
      Log.printf("[steam] %.0f g refilled: pulses stop until steam mode is entered again\n", STEAM_WATER_CAP_G);
    } else if (currentPressure < STEAM_OPEN_BAR) {
      float load = constrain(1 - currentPressure / STEAM_PULSE_POWER_STALL_BAR, 0.3f, 1.0f);
      if (now - lastAutoPulse >= (unsigned long)(STEAM_PULSE_EVERY_MS * load)) {
        lastAutoPulse = now;
        autoPulses++;
      }
    }
    autoOn = now - lastAutoPulse < STEAM_PULSE_ON_MS;
  }
  int wantPower = manual ? steamTestPower : STEAM_PULSE_POWER;
  bool want = ac && ((manual && phaseOn) || autoOn) && !steamTestTimedOut;
  if (want && !pumpOn) pumpOnSince = now;
  if (want && now - pumpOnSince > STEAM_PUMP_MAX_MS) {
    steamTestTimedOut = true;
    want = false;
    Log.println("[steam] pump on for 60 s: stopped, set p again to resume");
  }
  int power = want ? wantPower : 0;
  if (otaActive) lastPower = kPowerUnsent;
  if (power != lastPower) { pump.setBrightness(power); lastPower = powerToRemember(power); }
  pumpOn = want;

  if (now - lastLog >= STEAM_LOG_MS) {
    lastLog = now;
    Log.printf("[steam] %lu,%.1f,%.2f,%d,%d,%d,%d,%d\n", now, input - offset, currentPressure,
               pressureRaw, pressureRawAvg, ac ? 1 : 0, power, heaterPower255);
  }
}

void steamTestCommand(int power, bool pulses, int onMs, int everyMs, int count) {
  steamTestPower = constrain(power, 0, 255);
  pulseCount = 0;
  if (steamTestPower > 0 && pulses) {
    pulseOnMs    = constrain(onMs, 20, 5000);
    pulseEveryMs = constrain(everyMs, (int)pulseOnMs + 20, 60000);
    pulseCount   = constrain(count, 1, 50);
    pulseStart   = millis();
    Log.printf("[steam] power %d, %d pulses of %lu ms every %lu ms\n",
               steamTestPower, pulseCount, pulseOnMs, pulseEveryMs);
  } else {
    Log.printf("[steam] power %d\n", steamTestPower);
  }
  steamTestTimedOut = false;
}

int steamTestPowerNow() { return steamTestPower; }

void steam(){

  if (input > steamSetpoint - 5 && !steaming){
    beepBuzzer(3,100,100);
    steaming = true;
  }
  if (input < steamSetpoint - 20 && steaming){steaming = false;}

}
