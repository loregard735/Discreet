#include "Heater.h"

#include <Arduino.h>

#include "HeatPulse.h"
#include "HttpTask.h"
#include "Pins.h"
#include "Profiles.h"
#include "Pump.h"
#include "Shot.h"
#include "Steam.h"
#include "WebLog.h"

double setpoint, input, output, setpointBoot;
double Kp = 48.0, Ki = 8, Kd = 50.0;

double heatPulseStartSecs = 1;
double heatPulseExtractionSecs = 2;
double heatPulseLeadSecs = 0;
double heatFlowPercent = 80;
uint8_t heaterPower255 = 0;
static double flowHeat255 = 0;
double pidTarget;
static heat::HeatPulses heatPulses;

PID myPID(&input, &output, &pidTarget, Kp, Ki, Kd, DIRECT);

double steamSetpoint;
int offset = 9; // Due to probe location. If you ask for 100 you will get 91, tune this variable.
bool probeFault = false;

static const int PID_INTERVAL = 250;  // >= MAX6675 conversion time (~220 ms)
static const int PID_SAMPLE = 1000;
static const double ROOM_C = 25;
static const double STEAM_PROBE_C = 142;
static const double STEAM_HOLD_OUTPUT = 39;
static const double HOLD_OUTPUT_PER_C = STEAM_HOLD_OUTPUT / (STEAM_PROBE_C - ROOM_C);
static const double MIN_PROPORTIONAL_BAND = 2.0;
static const double MAX_PROPORTIONAL_BAND = 15.0;
static const double FULL_POWER_HYSTERESIS = 2.0;
static const double HEAT_PULSE_MAX_OVER_C = 4;

static unsigned long lastPIDTime = 0;

// Thermocouple bit-bang SPI (MAX6675). Adafruit's max6675 lib returns one good
// sample then zeros on this board; a slow clock + SO pull-up + 220 ms conversion
// wait is reliable (see tools/sensor-test).
static void thermoPinsInit() {
  pinMode(thermoCS, OUTPUT);
  digitalWrite(thermoCS, HIGH);
  pinMode(thermoCLK, OUTPUT);
  digitalWrite(thermoCLK, LOW);
  pinMode(thermoDO, INPUT_PULLUP);
}

static uint8_t thermoSpiBit() {
  digitalWrite(thermoCLK, HIGH);
  delayMicroseconds(10);
  uint8_t b = digitalRead(thermoDO);
  digitalWrite(thermoCLK, LOW);
  delayMicroseconds(10);
  return b;
}

// Blocking read: waits for the MAX6675 conversion window, then clocks 16 bits.
static double readThermoCelsius() {
  static unsigned long lastCsHigh = 0;
  unsigned long now = millis();
  unsigned long elapsed = lastCsHigh ? (now - lastCsHigh) : 0;
  if (!lastCsHigh || elapsed < 250) {
    delay(lastCsHigh ? (250 - elapsed) : 250);
  }

  digitalWrite(thermoCS, LOW);
  delayMicroseconds(10);

  uint16_t v = 0;
  for (int i = 0; i < 16; i++) {
    v = (uint16_t)((v << 1) | thermoSpiBit());
  }

  digitalWrite(thermoCS, HIGH);
  lastCsHigh = millis();

  if (v & 0x4) return NAN;  // open thermocouple
  return (v >> 3) * 0.25;
}

void heaterBegin() {
  // Thermocouple pins before the first PID read
  thermoPinsInit();

  // PID setup
  myPID.SetTunings(Kp, Ki, Kd); // the PID object was built with the compiled-in defaults, before config.json was read
  myPID.SetSampleTime(PID_SAMPLE);
  myPID.SetOutputLimits(0, 255);
  myPID.SetMode(AUTOMATIC);
}

static void handOverToPIDAtHoldingPower() {
  output = constrain(HOLD_OUTPUT_PER_C * (setpoint - ROOM_C), 0, 255);
  myPID.SetMode(AUTOMATIC);
}

static bool heatPulseOn() {
  static bool wasOn = false;
  bool on = false;
  if (!acDetected) {
    heatPulses.reset();
  } else if (shotPumpRunning() && !inSteamMode()) {
    on = heatPulses.on(millis() - acDetectedTime, shotSecsToExtraction(), heatPulseStartSecs, heatPulseLeadSecs,
                       heatPulseExtractionSecs) &&
         input < setpoint + HEAT_PULSE_MAX_OVER_C;
  }
  if (on != wasOn) Log.printf("[heater] pulse %s at %.1f s, %.1f C\n", on ? "on" : "off", (millis() - acDetectedTime) / 1000.0, input - offset);
  wasOn = on;
  return on;
}

static void addFlowHeat() {
  bool flowing = shotPumpRunning() && !inSteamMode();
  flowHeat255 = flowing ? heat::flowHeat255(shotCupFlowGPerS(), setpoint - offset, heatFlowPercent) : 0;
  myPID.SetOutputLimits(-flowHeat255, 255 - flowHeat255);
}

static void takeFullPower() {
  if (myPID.GetMode() == AUTOMATIC) myPID.SetMode(MANUAL);
  output = 255;
}

static void fullPowerUntilProportionalBand() {
  double proportionalBand = constrain(255.0 / max(myPID.GetKp(), 1.0),
                                      MIN_PROPORTIONAL_BAND, MAX_PROPORTIONAL_BAND);
  double error = pidTarget - input;
  if (error > proportionalBand + FULL_POWER_HYSTERESIS) {
    takeFullPower();
  } else if (myPID.GetMode() == MANUAL && error <= proportionalBand) {
    handOverToPIDAtHoldingPower();
  }
}

static const unsigned long SSR_WINDOW = 1000;
static unsigned long ssrWindowStart = 0;

static void driveSSR() {
  unsigned long now = millis();
  if (now - ssrWindowStart >= SSR_WINDOW) ssrWindowStart = now;
  bool pulse = heatPulseOn();
  double power = pulse ? 255 : constrain(output + flowHeat255, 0.0, 255.0);
  heaterPower255 = (uint8_t)power;
  digitalWrite(SSR_PIN, pulse || (now - ssrWindowStart) < power * SSR_WINDOW / 255.0 ? HIGH : LOW);
}

static const unsigned long OTA_LOG_MS = 1000;

static void holdHeaterOffForOta() {
  bool wasOn = digitalRead(SSR_PIN);
  digitalWrite(SSR_PIN, LOW);
  unsigned long now = millis();
  if (now - lastPIDTime >= PID_INTERVAL) {
    lastPIDTime = now;
    input = readThermoCelsius();
  }
  static unsigned long lastLog = 0;
  if (now - lastLog >= OTA_LOG_MS) {
    lastLog = now;
    Log.printf("[ota] heater was %s pump %d\n", wasOn ? "on" : "off", pump.getBrightness());
  }
}

void runPID() {
  if (otaActive) {
    holdHeaterOffForOta();
    return;
  }

  unsigned long PIDnow = millis();

  if ((PIDnow - lastPIDTime >= PID_INTERVAL)) {
    lastPIDTime = PIDnow;

    input = readThermoCelsius();

    if (isnan(input) || input < 0 || input > 160) {
      output = 0;
      heaterPower255 = 0;
      digitalWrite(SSR_PIN, LOW); // SSR Off
      if (!probeFault) {  // once per fault, not 4x a second
        probeFault = true;
        Log.printf("[warn] thermocouple invalid (%s) -> heater forced off\n",
                      isnan(input) ? "no reading" : input < 0 ? "below 0 C" : "above 160 C");
      }
      return; // Exit function, SSR stays off
    }
    if (probeFault) {
      probeFault = false;
      Log.printf("[warn] thermocouple back: %.2f C\n", input);
    }

    pidTarget = setpoint;
    addFlowHeat();
    if (heat::steamFullPower(steamWandOpen(), input, pidTarget)) takeFullPower();
    else fullPowerUntilProportionalBand();
    myPID.Compute();
  }
  if (!probeFault) driveSSR();
}
