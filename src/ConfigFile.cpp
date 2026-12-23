#include "ConfigFile.h"

#include <SD.h>
#include <SPI.h>
#include <atomic>

#include "BleLink.h"
#include "ConfigRecovery.h"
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
static std::atomic<uint32_t> configGeneration{0};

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

  ConfigDoc doc;
  bool tooBig = false;
  auto read = [&](const char *path, bool &opened) {
    File f = SD.open(path);
    opened = (bool)f;
    if (!f) return false;
    DeserializationError e = deserializeJson(doc, f);
    f.close();
    tooBig = e == DeserializationError::NoMemory || !doc.capacity();
    return !e && doc.is<JsonObject>();
  };
  bool mainExists = SD.exists(CONFIG_PATH), tmpExists = SD.exists(CONFIG_TMP_PATH);
  bool opened = false, mainOk = false, tmpOk = false;
  if (mainExists) mainOk = read(CONFIG_PATH, opened);
  bool mainTooBig = mainExists && tooBig;
  if (!mainOk && tmpExists) {
    bool tmpOpened;
    tmpOk = read(CONFIG_TMP_PATH, tmpOpened);
    if (!mainExists || mainTooBig) opened = tmpOk;
    else if (!tmpOk) read(CONFIG_PATH, opened);
  } else if (mainTooBig) {
    opened = false;
  }
  cfgfile::MainState main = !mainExists ? cfgfile::MAIN_MISSING
                            : mainTooBig ? cfgfile::MAIN_TOO_BIG
                            : mainOk     ? cfgfile::MAIN_PARSES
                                         : cfgfile::MAIN_DAMAGED;
  cfgfile::BootPlan plan = cfgfile::bootPlan(main, tmpExists, tmpOk);
  if (mainTooBig)
    Log.printf("[cfg] config.json too large to read, files left as they are; %s\n",
               tmpOk ? "read config.tmp" : "defaults used");
  if (plan.removeTmp) SD.remove(CONFIG_TMP_PATH);
  bool badKept = false;
  if (plan.keepBadMain) {
    SD.remove(CONFIG_BAD_PATH);
    badKept = SD.rename(CONFIG_PATH, CONFIG_BAD_PATH);
    if (!badKept) plan.restoreTmp = false;
  }
  if (plan.read == cfgfile::TMP && !mainTooBig)
    Log.printf("[cfg] config.json %s, read config.tmp (%s)\n",
               !mainExists ? "missing"
               : badKept   ? "unreadable, kept as config.bad"
                           : "unreadable, could not be renamed to config.bad, left in place",
               !plan.restoreTmp ? "not restored"
               : SD.rename(CONFIG_TMP_PATH, CONFIG_PATH) ? "restored as config.json" : "rename failed");

  if (opened) {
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

const char *configReadPath() {
  switch (cfgfile::readFrom(SD.exists(CONFIG_PATH), SD.exists(CONFIG_TMP_PATH))) {
    case cfgfile::MAIN: return CONFIG_PATH;
    case cfgfile::TMP: return CONFIG_TMP_PATH;
    default: return nullptr;
  }
}

bool configReplace(const JsonDocument &doc) {
  size_t want = measureJsonPretty(doc);
  File out = SD.open(CONFIG_TMP_PATH, FILE_WRITE);
  if (!out) return false;
  size_t wrote = serializeJsonPretty(doc, out);
  out.close();
  File check = SD.open(CONFIG_TMP_PATH, FILE_READ);
  size_t onCard = check ? check.size() : 0;
  if (check) check.close();
  if (wrote != want || onCard != want) {
    SD.remove(CONFIG_TMP_PATH);
    return false;
  }
  return SD.remove(CONFIG_PATH) && SD.rename(CONFIG_TMP_PATH, CONFIG_PATH);
}

bool configRestoreTmp() {
  if (SD.exists(CONFIG_PATH) || !SD.exists(CONFIG_TMP_PATH)) return true;
  bool ok = SD.rename(CONFIG_TMP_PATH, CONFIG_PATH);
  Log.printf("[cfg] config.json missing: config.tmp %s\n", ok ? "restored as config.json" : "could not be renamed");
  return ok;
}

void recipeChanged() {
  bumpChangeCounter();
  recipeDirty = true;
  recipeChangedAt = millis();
}

void configApplied() {
  configGeneration++;
  recipeChanged();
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

static void writeRecipe(const JsonDocument &recipe, const String &summary, uint32_t generation) {
  if (generation != configGeneration) return;
  ConfigDoc doc;
  if (!doc.capacity()) { Log.println("[cfg] recipe not saved: out of memory"); return; }
  if (!configRestoreTmp()) { Log.println("[cfg] recipe not saved: config.json missing"); return; }
  File in = SD.open(CONFIG_PATH, FILE_READ);
  if (!in) { Log.println("[cfg] recipe not saved: no config.json"); return; }
  DeserializationError err = deserializeJson(doc, in);
  in.close();
  if (err) { Log.printf("[cfg] recipe not saved: config.json unreadable (%s)\n", err.c_str()); return; }

  for (JsonPairConst kv : recipe.as<JsonObjectConst>()) doc[kv.key()] = kv.value();
  doc.remove("profile");
  if (!configReplace(doc)) {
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
  uint32_t generation = configGeneration;
  if (storageSubmit([recipe, text, generation] { writeRecipe(recipe, text, generation); })) recipeDirty = false;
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
