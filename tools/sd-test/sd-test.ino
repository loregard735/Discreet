// Standalone SD card smoke test for Discreet pinout.
// Breadboard wiring (same GPIOs as Discreet.ino):
//   Module CS   -> GPIO 32
//   Module SCK  -> GPIO 33
//   Module MOSI -> GPIO 25
//   Module MISO -> GPIO 26
//   Module VCC  -> 5V if the module has a 3.3V regulator (AMS1117),
//                  else 3V3 for regulator-less modules
//   Module GND  -> GND
// Format the card FAT32. Prefer <= 32 GB.

#include <SPI.h>
#include <SD.h>

#define SD_CS   32
#define SD_MOSI 25
#define SD_MISO 26
#define SD_SCK  33

static const uint32_t SPEEDS[] = {
  4000000,   // 4 MHz — most reliable on jumper wires
  10000000,  // 10 MHz
  25000000,  // library default-ish
};

static const char* cardTypeName(uint8_t type) {
  switch (type) {
    case CARD_MMC:  return "MMC";
    case CARD_SD:   return "SDSC";
    case CARD_SDHC: return "SDHC";
    default:        return "UNKNOWN";
  }
}

static void printWiring() {
  Serial.println();
  Serial.println("=== Discreet SD smoke test ===");
  Serial.println("Wire the module like this:");
  Serial.println("  CS   -> GPIO 32");
  Serial.println("  SCK  -> GPIO 33");
  Serial.println("  MOSI -> GPIO 25");
  Serial.println("  MISO -> GPIO 26");
  Serial.println("  VCC  -> 5V (regulated module) or 3V3 (bare)");
  Serial.println("  GND  -> GND");
  Serial.println("Card: FAT32, preferably <= 32 GB.");
  Serial.println();
}

static bool tryMount(uint32_t hz) {
  SD.end();
  SPI.end();
  delay(50);

  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  Serial.printf("Trying SD.begin(CS=%d, SPI, %lu Hz)... ", SD_CS, (unsigned long)hz);

  if (!SD.begin(SD_CS, SPI, hz)) {
    Serial.println("FAIL");
    return false;
  }

  Serial.println("OK");
  return true;
}

static void reportCard() {
  uint8_t type = SD.cardType();
  if (type == CARD_NONE) {
    Serial.println("Mounted, but cardType is NONE — reseat the card.");
    return;
  }

  uint64_t bytes = SD.cardSize();
  Serial.printf("Card type : %s\n", cardTypeName(type));
  Serial.printf("Card size : %.2f MB\n", bytes / (1024.0 * 1024.0));
  Serial.printf("Used      : %.2f MB\n", SD.usedBytes() / (1024.0 * 1024.0));

  File root = SD.open("/");
  if (!root) {
    Serial.println("Could not open /");
    return;
  }

  Serial.println("Root listing:");
  int count = 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    Serial.printf("  %s%s  (%u bytes)\n", f.name(), f.isDirectory() ? "/" : "", (unsigned)f.size());
    f.close();
    if (++count >= 32) {
      Serial.println("  ...");
      break;
    }
  }
  root.close();
  if (count == 0) Serial.println("  (empty)");

  if (SD.exists("/config.json")) {
    Serial.println("Found /config.json");
  } else {
    Serial.println("No /config.json (optional for this test).");
  }
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  printWiring();

  bool ok = false;
  for (uint32_t hz : SPEEDS) {
    if (tryMount(hz)) {
      reportCard();
      ok = true;
      break;
    }
  }

  Serial.println();
  if (ok) {
    Serial.println("RESULT: SD OK — module, wiring and card are fine.");
  } else {
    Serial.println("RESULT: SD FAILED — check wiring, VCC (5V vs 3V3), card format, DuPont contacts.");
  }
  Serial.println("Retrying every 5 s. Reset or reseat wires anytime.");
}

void loop() {
  delay(5000);
  Serial.println();
  Serial.println("--- retry ---");

  bool ok = false;
  for (uint32_t hz : SPEEDS) {
    if (tryMount(hz)) {
      reportCard();
      ok = true;
      break;
    }
  }

  Serial.println(ok ? "RESULT: SD OK" : "RESULT: SD FAILED");
}
