#include "Steam.h"

#include "Buzzer.h"
#include "Heater.h"
#include "Pins.h"
#include "Pump.h"
#include "Shot.h"
#include "WebLog.h"

String brewTemp;
static bool steaming = false;

static int steamTestPower = 0;
static unsigned long pulseOnMs = 0, pulseEveryMs = 0, pulseStart = 0;
static int pulseCount = 0;
static const unsigned long STEAM_LOG_MS = 100;
static const unsigned long STEAM_PUMP_MAX_MS = 60000;
static const unsigned long PUMP_SWITCH_ON_WINDOW_MS = 300;
static const unsigned long PUMP_SWITCH_OFF_MS = 1000;
static bool steamTestTimedOut = false;
bool steamLeverHeld = false;
volatile bool steamMode = false;
bool inSteamMode() { return steamMode; }

void steamTest() {
  static bool wasSteam = false;
  static unsigned long lastLow = 0, lastLog = 0, pumpOnSince = 0;
  static bool pumpOn = false;
  static int lastPower = -1;

  unsigned long now = millis();
  if (digitalRead(zeroCrossPin) == LOW) lastLow = now;
  bool ac = now - lastLow < PUMP_SWITCH_ON_WINDOW_MS;
  if (steamLeverHeld && now - lastLow > PUMP_SWITCH_OFF_MS) {
    steamLeverHeld = false;
    Log.println("[steam] pump switch off: shots allowed again");
  }

  bool steam = inSteamMode() && !acDetected;
  if (steam && ac) steamLeverHeld = true;
  if (!steam) {
    if (wasSteam) { pump.setBrightness(0); Log.println("[steam] test off"); }
    wasSteam = false;
    return;
  }
  if (!wasSteam) {
    Log.println("[steam] test on: ms,tempC,bar,raw,rawAvg16,ac,power");
    wasSteam = true;
    pumpOn = false;
    lastPower = -1;
    steamTestTimedOut = false;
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
  bool want = ac && steamTestPower > 0 && phaseOn && !steamTestTimedOut;
  if (want && !pumpOn) pumpOnSince = now;
  if (want && now - pumpOnSince > STEAM_PUMP_MAX_MS) {
    steamTestTimedOut = true;
    want = false;
    Log.println("[steam] pump on for 60 s: stopped, set p again to resume");
  }
  int power = want ? steamTestPower : 0;
  if (power != lastPower) { pump.setBrightness(power); lastPower = power; }
  pumpOn = want;

  if (now - lastLog >= STEAM_LOG_MS) {
    lastLog = now;
    Log.printf("[steam] %lu,%.1f,%.2f,%d,%d,%d,%d\n", now, input - offset, currentPressure,
               pressureRaw, pressureRawAvg, ac ? 1 : 0, pumpOn ? steamTestPower : 0);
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
