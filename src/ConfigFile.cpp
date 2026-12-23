#include "ConfigFile.h"

#include <SD.h>
#include <SPI.h>

#include "BleLink.h"
#include "BlePolicy.h"
#include "BleScale.h"
#include "Buzzer.h"
#include "Heater.h"
#include "Pins.h"
#include "Profiles.h"
#include "Shot.h"
#include "Storage.h"
#include "WebLog.h"
#include "WifiLink.h"

bool configLoaded = false;

static bool recipeDirty = false;
static unsigned long recipeChangedAt = 0;

void startSD(){
  SdLock lock;
  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (!SD.begin(SD_CS)) {
    Log.println("SD card initialization failed!");
    beepBuzzer(3,1000,200);
  } else {
    Log.println("SD card initialized.");
    beepBuzzer(1,100,100);
  }
}

void loadSDConfig() {
  SdLock lock;
  startSD();

  // Read config
  File configFile = SD.open("/config.json");
  if (configFile) {
    StaticJsonDocument<1024> doc;
    deserializeJson(doc, configFile);
    configFile.close();

    configLoaded = true;
    ssid = doc["ssid"] | "";
    password = doc["password"] | "";
    Kp = doc["Kp"] | Kp;
    Ki = doc["Ki"] | Ki;
    Kd = doc["Kd"] | Kd;
    setpoint = doc["setpoint"] | setpoint;
    offset = doc["offset"] | offset;
    targetWeight = constrain((double)(doc["targetWeight"] | targetWeight), 0.0, TARGET_WEIGHT_MAX);
    weightOffset = doc["weightOffset"] | weightOffset;
    steamSetpoint = doc["steamSetpoint"] | steamSetpoint;
    shotBoostC    = constrain((double)(doc["shotBoost"] | shotBoostC), 0.0, 10.0);
    shotBoostSecs = constrain((int)(doc["shotBoostSecs"] | shotBoostSecs), 0, 60);
    PIDonly = doc["PIDonly"] | PIDonly;
    bleScaleOn = doc["bleScale"] | true;
    weightStopOn = doc["weightStop"] | true;
    bluetoothOnlyAfterS = blepolicy::clampBluetoothOnlyAfterS(doc["bluetoothOnlyAfterS"] | 0L);
    // Recipe saved from the brew screen (saveRecipeIfChanged)
    pressuresetpoint    = constrain((int)(doc["pressure"]    | pressuresetpoint), 3, 13);
    preinftime          = constrain((int)(doc["preinfusion"] | preinftime), 0, 20);
    PrePressureSetpoint = constrain((int)(doc["prePressure"] | PrePressureSetpoint), 1, 9);
    bloomtime           = constrain((int)(doc["bloom"]       | bloomtime), 0, 20);
    profileIdFromConfig = (const char *)(doc["profileId"] | "");
    if (!doc.containsKey("profileId")) profileNameFromOldConfig = (const char *)(doc["profile"] | "");

    setpoint = setpoint + offset;
    setpointBoot = setpoint;
    steamSetpoint = steamSetpoint + offset;

  } else {
    Kp = 80;
    Ki = 6;
    Kd = 55;
    offset = 9;
    setpoint = 93 + offset;   // same as the SD path: the PID target includes the probe offset
    setpointBoot = setpoint;
    steamSetpoint = 140 + offset;
  }

  //end SD and SPI
  SD.end();
  SPI.end();  // fully kill SPI
  delay(200);
}

void recipeChanged() {
  bumpChangeCounter();
  recipeDirty = true;
  recipeChangedAt = millis();
}

// The recipe keys of config.json (setpoint is the brew one, even in steam mode).
// Strings are copied: the document outlives this call.
static void putRecipe(JsonDocument &doc) {
  doc["setpoint"]     = setpointBoot - offset;
  doc["targetWeight"] = targetWeight;
  doc["weightOffset"] = weightOffset;
  doc["pressure"]     = pressuresetpoint;
  doc["preinfusion"]  = preinftime;
  doc["prePressure"]  = PrePressureSetpoint;
  doc["bloom"]        = bloomtime;
  doc["profileId"]    = String(profileOn ? activeProfileId : "");
}

static void writeRecipe(const JsonDocument &recipe, const String &summary) {
  DynamicJsonDocument doc(1024);
  if (!doc.capacity()) { Log.println("[cfg] recipe not saved: out of memory"); return; }
  File in = SD.open("/config.json", FILE_READ);
  if (!in) { Log.println("[cfg] recipe not saved: no config.json"); return; }
  DeserializationError err = deserializeJson(doc, in);
  in.close();
  if (err) { Log.printf("[cfg] recipe not saved: config.json unreadable (%s)\n", err.c_str()); return; }

  for (JsonPairConst kv : recipe.as<JsonObjectConst>()) doc[kv.key()] = kv.value();
  doc.remove("profile");
  File out = SD.open("/config.tmp", FILE_WRITE);
  if (!out) { Log.println("[cfg] recipe not saved: cannot write"); return; }
  bool ok = serializeJsonPretty(doc, out) > 0;
  out.close();
  if (!ok || !SD.remove("/config.json") || !SD.rename("/config.tmp", "/config.json")) {
    Log.println("[cfg] recipe not saved: write failed");
    return;
  }
  Log.printf("[cfg] recipe saved: %s\n", summary.c_str());
}

void saveRecipeIfChanged() {
  if (!recipeDirty || acDetected || millis() - recipeChangedAt < 3000) return;

  StaticJsonDocument<256> recipe;
  putRecipe(recipe);
  char summary[160];
  snprintf(summary, sizeof(summary), "%.0f C, %d bar, preinfusion %ds @ %d bar, bloom %ds, target %.1f g (-%.1f g), profile '%s'",
           setpointBoot - offset, pressuresetpoint, preinftime, PrePressureSetpoint, bloomtime,
           targetWeight, weightOffset, profileOn ? activeProfile.name : "");
  String text = summary;
  if (storageSubmit([recipe, text] { writeRecipe(recipe, text); })) recipeDirty = false;
}

float cfgValue(JsonDocument &doc, const char *key, float lo, float hi,
               float def, float current, bool &fixed) {
  float v = doc[key].is<float>() ? doc[key].as<float>() : current;
  if (isnan(v) || v < lo || v > hi) {
    Log.printf("Config: %s=%.2f out of range (%.0f-%.0f), using %.2f\n", key, v, lo, hi, def);
    v = def;
    fixed = true;
  }
  doc[key] = v;
  return v;
}

void printConfig() {
  Log.printf("[cfg] config.json %s\n", configLoaded ? "loaded" : "NOT loaded, using built-in defaults");
  Log.printf("[cfg] brew %.1f C (setpoint %.1f, offset %d) | steam %.1f C | PIDonly=%d | bleScale=%d | weightStop=%d\n",
                setpoint - offset, setpoint, offset, steamSetpoint - offset, PIDonly,
                (int)bleScaleOn, (int)weightStopOn);
  Log.printf("[cfg] Bluetooth only after %d s (0 = Wi-Fi only)\n", bluetoothOnlyAfterS);
  Log.printf("[cfg] PID in use %.1f/%.1f/%.1f | in config %.1f/%.1f/%.1f\n",
                myPID.GetKp(), myPID.GetKi(), myPID.GetKd(), Kp, Ki, Kd);
  if (myPID.GetKp() != Kp || myPID.GetKi() != Ki || myPID.GetKd() != Kd) {
    Log.println("[cfg] PID rejected the config.json tunings (negative value?), keeping the ones in use");
  }
  Log.printf("[cfg] shot boost +%.1f C fading over %d s\n", shotBoostC, shotBoostSecs);
  Log.printf("[cfg] shot: preinfusion %ds @ %d bar, bloom %ds, extraction %d bar, target %.0f g (-%.0f g)\n",
                preinftime, PrePressureSetpoint, bloomtime, pressuresetpoint, targetWeight, weightOffset);
  if (profileOn) Log.printf("[cfg] profile '%s' (%d phases) replaces the recipe above\n", activeProfile.name, activeProfile.nPhases);
}
