// Bench test for the pump dimmer, with a halogen lamp as the load.
// Same pins and library as Discreet.ino: Z-C sync on GPIO19 (pull-up), gate on GPIO18.
//
// Build (build.mjs adds -DNETWORK_FREQ_RUNTIME -DMONITOR_FREQUENCY -DFILTER_INT_PERIOD,
// which reach the library too; see "Dimmer flags" in tools/firmware/README.md):
//   DISCREET_SKETCH=tools/dimmer-test node tools/firmware/build.mjs build
// FILTER_INT_PERIOD drops Z-C pulses that come too early. On the bench module a spurious
// pulse shows up ~530 us after the real one, about once every 6 half-cycles; unfiltered,
// it restarts the gate timing and reads as 76-98 Hz. Add -DPRINT_INT_PERIOD to see them.
//
// AC wiring: mains L -> dimmer L, dimmer OUT -> lamp, mains N -> dimmer N AND lamp.
// The dimmer needs N: its zero-cross optocoupler sits between L and N.
//
// Serial commands (115200, send with newline):
//   0..255  set brightness (the pump runs in 120..255 in Discreet.ino)
//   r       ramp 0 -> 255 -> 0 and repeat, any other command stops it
//   s       sweep the pump's range: 120, 150, 180, 210, 255, 3 s each
//   f       re-detect the mains frequency

#if !defined(NETWORK_FREQ_RUNTIME) || !defined(MONITOR_FREQUENCY) || !defined(FILTER_INT_PERIOD)
#error "build with -DNETWORK_FREQ_RUNTIME -DMONITOR_FREQUENCY -DFILTER_INT_PERIOD (see the top of this file)"
#endif

#include <dimmable_light.h>

#define syncPin      19
#define thyristorPin 18

DimmableLight light(thyristorPin);

enum Mode { MANUAL, RAMP, SWEEP };
static Mode mode = MANUAL;
static int rampVal = 0, rampStep = 5;
static uint8_t sweepIdx = 0;
static const uint8_t SWEEP_STEPS[] = {120, 150, 180, 210, 255};
static uint32_t lastStep = 0, lastReport = 0;
static float mainsHz = 0;

// Waits for the zero-cross monitor, then fixes the library's semi-period to 50 or 60 Hz.
// Until this succeeds the library has no semi-period and the lamp stays off.
static bool detectMains() {
  Serial.println("Detecting mains frequency on Z-C (GPIO19)...");
  float hz = 0;
  for (int i = 0; i < 20 && hz == 0; i++) {
    delay(100);
    hz = DimmableLight::getDetectedFrequency();
  }
  if (hz == 0) {
    Serial.println("  NO zero-cross signal. Check: AC on dimmer L AND N, Z-C wire to GPIO19, module VCC/GND.");
    return false;
  }
  Serial.printf("  measured %.2f Hz\n", hz);
  if (hz > 45 && hz < 55)      mainsHz = 50;
  else if (hz > 55 && hz < 65) mainsHz = 60;
  else {
    Serial.println("  not 50/60 Hz: noisy Z-C, or the module pulses once per period instead of per half-period.");
    return false;
  }
  DimmableLight::setFrequency(mainsHz);
  light.setBrightness(0);  // recompute the delay for the new semi-period
  Serial.printf("  using %.0f Hz (semi-period %u us)\n", mainsHz, (unsigned)(500000 / mainsHz));
  return true;
}

static void setBri(int v) {
  v = constrain(v, 0, 255);
  if (mainsHz == 0) {
    Serial.println("no mains frequency yet, send 'f'");
    return;
  }
  light.setBrightness(v);
}

static void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { line += c; continue; }
    line.trim();
    if (line.length() == 0) continue;

    if (line == "r") {
      mode = RAMP; rampVal = 0; rampStep = 5;
      Serial.println("ramp on");
    } else if (line == "s") {
      mode = SWEEP; sweepIdx = 0; lastStep = 0;
      Serial.println("sweep 120..255");
    } else if (line == "f") {
      mode = MANUAL; setBri(0);
      detectMains();
    } else if (isDigit(line[0])) {
      mode = MANUAL;
      setBri(line.toInt());
      Serial.printf("brightness %d\n", light.getBrightness());
    } else {
      Serial.println("? commands: 0..255 | r | s | f");
    }
    line = "";
  }
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println();
  Serial.println("=== Discreet dimmer test ===");
  Serial.println("Z-C=19 (pull-up)  gate=18");

  DimmableLight::setSyncPin(syncPin);
  DimmableLight::setSyncPullup(true);  // an unplugged Z-C pin must not float
  // Provisional 60 Hz until detectMains(): with FILTER_INT_PERIOD a zero semi-period makes
  // the library drop every Z-C pulse. 60 Hz is the shorter semi-period, so on 50 Hz mains
  // the filter still lets the real pulses through.
  DimmableLight::setFrequency(60);
  // The light was constructed while the semi-period was still 0 (NETWORK_FREQ_RUNTIME), so
  // its gate delay is 0, which means fully ON at the first zero-cross. Turn it off now.
  light.setBrightness(0);
  DimmableLight::begin();
  // Only after begin(): begin() already attached the Z-C interrupt, so this just keeps it.
  // Called before, the library calls attachInterrupt() inside noInterrupts() and the
  // interrupt watchdog resets the ESP32 in a loop.
  DimmableLight::frequencyMonitorAlwaysOn(true);

  detectMains();
  Serial.println("commands: 0..255 | r (ramp) | s (sweep 120..255) | f (re-detect)");
}

void loop() {
  handleSerial();
  uint32_t now = millis();

  if (mode == RAMP && now - lastStep >= 60) {
    lastStep = now;
    rampVal += rampStep;
    if (rampVal >= 255) { rampVal = 255; rampStep = -rampStep; }
    if (rampVal <= 0)   { rampVal = 0;   rampStep = -rampStep; }
    setBri(rampVal);
  }

  if (mode == SWEEP && (lastStep == 0 || now - lastStep >= 3000)) {
    lastStep = now;
    if (sweepIdx >= sizeof(SWEEP_STEPS)) {
      mode = MANUAL; setBri(0);
      Serial.println("sweep done, lamp off");
    } else {
      setBri(SWEEP_STEPS[sweepIdx]);
      Serial.printf("sweep: %u\n", SWEEP_STEPS[sweepIdx]);
      sweepIdx++;
    }
  }

  if (now - lastReport >= 2000) {
    lastReport = now;
    Serial.printf("Z-C %.2f Hz | brightness %u\n",
                  DimmableLight::getDetectedFrequency(), light.getBrightness());
  }
}
