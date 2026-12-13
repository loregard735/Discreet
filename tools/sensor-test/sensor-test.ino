// Bench smoke test: MAX6675 + pressure, with raw bit dump.
// Same pinout as Discreet.ino.

#define thermoCS  22
#define thermoCLK 23
#define thermoDO  21
#define pressurepin 34

static const float maxPressure = 12.0;

static void thermoPinsInit() {
  pinMode(thermoCS, OUTPUT);
  digitalWrite(thermoCS, HIGH);  // idle: allow conversion
  pinMode(thermoCLK, OUTPUT);
  digitalWrite(thermoCLK, LOW);
  pinMode(thermoDO, INPUT_PULLUP);
}

static uint8_t spiBit() {
  digitalWrite(thermoCLK, HIGH);
  delayMicroseconds(10);
  uint8_t b = digitalRead(thermoDO);
  digitalWrite(thermoCLK, LOW);
  delayMicroseconds(10);
  return b;
}

// MAX6675: force CS high → wait conversion → clock out 16 bits.
static uint16_t readMax6675Raw() {
  digitalWrite(thermoCS, HIGH);
  delay(250);  // conversion time ~220 ms
  digitalWrite(thermoCS, LOW);
  delayMicroseconds(10);

  uint16_t v = 0;
  for (int i = 0; i < 16; i++) {
    v <<= 1;
    v |= spiBit();
  }

  digitalWrite(thermoCS, HIGH);
  return v;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  analogReadResolution(12);
  analogSetPinAttenuation(pressurepin, ADC_11db);
  thermoPinsInit();

  Serial.println();
  Serial.println("=== Discreet sensor raw test ===");
  Serial.println("MAX6675: SCK=23 CS=22 SO=21  |  Pressure SIG=34");
  Serial.println("raw bit2=1 => open thermocouple; temp = (raw>>3)*0.25");
  Serial.println();
}

void loop() {
  uint16_t raw = readMax6675Raw();
  bool openTc = raw & 0x4;
  float c = (raw >> 3) * 0.25f;

  int praw = analogRead(pressurepin);
  float bar = praw * (maxPressure / 4095.0f);
  float vSig = praw * (3.3f / 4095.0f);

  Serial.printf(
    "tc_raw=0x%04X  open=%d  T=%6.2f C  |  P_raw=%4d  Vsig~%.2f V  P=%.2f bar  |  SO=%d CS=%d\n",
    raw, openTc ? 1 : 0, openTc ? NAN : c,
    praw, vSig, bar,
    digitalRead(thermoDO), digitalRead(thermoCS));

  delay(750);  // plus 250 ms inside read ≈ 1 s cadence
}
