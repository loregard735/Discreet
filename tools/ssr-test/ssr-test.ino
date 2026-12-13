// Bench test for the heater SSR, with a halogen lamp heating the thermocouple.
// Same pins and MAX6675 read as Discreet.ino: SSR on GPIO13 (HIGH = on),
// MAX6675 bit-bang SCK=23 CS=22 SO=21.
//
// Build / flash / watch:
//   DISCREET_SKETCH=tools/ssr-test node tools/firmware/build.mjs build
//   DISCREET_SKETCH=tools/ssr-test node tools/firmware/build.mjs upload
//   node tools/firmware/build.mjs monitor
//
// At boot the lamp turns on and stays on until the thermocouple reads TARGET_C (40 C),
// then it turns off and stays off: one heating run, no thermostat cycling.
// The temperature keeps printing either way, so you see the overshoot after cut-off.
//
// Safety: the lamp goes off on an invalid reading (open thermocouple, 0 C, > 160 C,
// same guard as Discreet.ino), and if 40 C is not reached in MAX_ON_MS (lamp not
// pointed at the probe, SSR not switching, wrong thermocouple).
//
// Serial commands (115200, send with newline):
//   r        new heating run (lamp on until the target)
//   o        lamp off now
//   20..120  set a new target in C and start a run

#define SSR_PIN      13
#define thyristorPin 18  // dimmer gate: held LOW so the pump dimmer never fires here

#define thermoCS  22
#define thermoCLK 23
#define thermoDO  21

static float targetC = 40.0;
static const uint32_t MAX_ON_MS = 5UL * 60 * 1000;  // 5 min

static bool heating = false;
static uint32_t runStart = 0;
static float peakC = 0;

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

// Blocking read: waits for the MAX6675 conversion window (~220 ms), then clocks 16 bits.
static double readThermoCelsius() {
  static unsigned long lastCsHigh = 0;
  unsigned long elapsed = lastCsHigh ? (millis() - lastCsHigh) : 0;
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

static void lampOff(const char *why) {
  digitalWrite(SSR_PIN, LOW);
  if (heating) {
    Serial.printf(">>> LAMP OFF: %s (after %.1f s)\n", why, (millis() - runStart) / 1000.0);
  }
  heating = false;
}

static void startRun() {
  peakC = 0;
  runStart = millis();
  heating = true;
  digitalWrite(SSR_PIN, HIGH);
  Serial.printf(">>> LAMP ON: heating to %.1f C\n", targetC);
}

static void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { line += c; continue; }
    line.trim();
    if (line.length() == 0) continue;

    if (line == "r") {
      startRun();
    } else if (line == "o") {
      lampOff("by command");
      Serial.println(">>> lamp off");
    } else if (isDigit(line[0])) {
      float t = line.toFloat();
      if (t >= 20 && t <= 120) {
        targetC = t;
        startRun();
      } else {
        Serial.println("target must be 20..120 C");
      }
    } else {
      Serial.println("? commands: r | o | 20..120");
    }
    line = "";
  }
}

void setup() {
  // Lamp off before anything else, so a reset never leaves it on.
  pinMode(SSR_PIN, OUTPUT);
  digitalWrite(SSR_PIN, LOW);
  pinMode(thyristorPin, OUTPUT);
  digitalWrite(thyristorPin, LOW);

  Serial.begin(115200);
  delay(1500);
  Serial.println();
  Serial.println("=== Discreet SSR test ===");
  Serial.println("SSR=13 (HIGH=on) | MAX6675 SCK=23 CS=22 SO=21");
  Serial.println("commands: r (new run) | o (off) | 20..120 (new target + run)");

  thermoPinsInit();
  double t = readThermoCelsius();
  if (isnan(t) || t <= 0 || t > 160) {
    Serial.printf("thermocouple invalid at boot (%s): lamp stays off. Fix it and send 'r'.\n",
                  isnan(t) ? "open" : String(t, 2).c_str());
    return;
  }
  Serial.printf("start temperature: %.2f C\n", t);
  if (t >= targetC) {
    Serial.printf("already at/above %.1f C: lamp stays off. Let it cool and send 'r'.\n", targetC);
    return;
  }
  startRun();
}

void loop() {
  handleSerial();

  double t = readThermoCelsius();  // ~250 ms per call
  bool valid = !isnan(t) && t > 0 && t <= 160;

  if (!valid) {
    lampOff(isnan(t) ? "thermocouple open" : "invalid reading");
  } else {
    if (t > peakC) peakC = t;
    if (heating && t >= targetC) lampOff("target reached");
    if (heating && millis() - runStart > MAX_ON_MS) lampOff("timeout, target not reached");
  }

  static uint32_t lastPrint = 0;
  if (millis() - lastPrint >= 500) {
    lastPrint = millis();
    if (valid) {
      Serial.printf("T=%6.2f C | target %.1f | peak %6.2f | lamp %s\n",
                    t, targetC, peakC, heating ? "ON" : "off");
    } else {
      Serial.printf("T=  ---   (%s) | lamp off\n", isnan(t) ? "open thermocouple" : "invalid");
    }
  }
}
