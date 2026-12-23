#include "src/BleCore.h"
#include "src/BleLink.h"
#include "src/BleScale.h"
#include "src/ConfigFile.h"
#include "src/Diagnostics.h"
#include "src/Heater.h"
#include "src/HttpTask.h"
#include "src/LoadCell.h"
#include "src/LoopBridge.h"
#include "src/Pins.h"
#include "src/Profiles.h"
#include "src/Pump.h"
#include "src/Shot.h"
#include "src/Steam.h"
#include "src/Storage.h"
#include "src/WebUi.h"
#include "src/WifiLink.h"

void setup() {
  valveRelayBegin();

  Serial.begin(115200);
  delay(2000);
  logBootId = esp_random();
  Log.printf("--- boot, reset reason: %s ---\n", resetReasonText(esp_reset_reason()));
  logCrumbsAfterReset(esp_reset_reason());

  pinMode(BUZZER_PIN, OUTPUT);

  loadSDConfig();
  startWiFi();
  if (blePhone) bleBegin();

  // Start SD card again after Wifi (having SD running and starting wifi breaks the SD card)
  startSD();
  storageBegin();
  profilesBegin();
  if (blePhone) bleLinkBegin();

  otaBegin();

  setupServerRoutes();

  //Dimmer Setup
  pinMode(SSR_PIN, OUTPUT);
  // Pull-up must be set through the dimmer library: DimmableLight::begin() re-applies
  // pinMode(zeroCrossPin, …) and would wipe a plain INPUT_PULLUP. Without it, an unplugged
  // Z-C pin floats, reads LOW, and starts a phantom shot that also kills temp reads.
  DimmableLight::setSyncPin(zeroCrossPin);
  DimmableLight::setSyncPullup(true);
  DimmableLight::begin();

  heaterBegin();

  startMDNS();

  xTaskCreatePinnedToCore(scaleTask, "scale", 8192, NULL, 1, &scaleTaskHandle, 0);
  loadCellBegin();

  printConfig();

  delay(2000); //delay before anything starts happening.

  httpTaskBegin();
  rebootIfLoopStallsSoHeaterCannotStayOn();
}

void loop() {
  crumb("shotsave"); if (!acDetected) shotRec.submitIfPending();
  crumb("recipe"); saveRecipeIfChanged();
  crumb("pressure"); GetPressure();
  crumb("queued"); loopRunQueued();
#if SELFTEST_STALL
  crumb("stall"); stallIfTestAsked();
#endif
  crumb("pid"); runPID();
  crumb("steam"); steam();
  crumb("steamtest"); steamTest();
  crumb("dbg"); debugStatus(); logStackHeadroom();
  crumb("manual"); manualLoop();
  crumb("shot"); shotLoop();
  crumb("end");
}
