#include "ConfigFile.h"

#include <SD.h>
#include <SPI.h>
#include <atomic>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>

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

#define SD_MOUNT "/sd"

static bool recipeDirty = false;
static unsigned long recipeChangedAt = 0;
static std::atomic<uint32_t> configGeneration{0};

void startSD(){
  SdLock lock;
  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (!SD.begin(SD_CS, SPI, 4000000, SD_MOUNT)) {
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
    heatPulseStartSecs      = constrain((double)(doc["heatPulseStartSecs"] | heatPulseStartSecs), 0.0, HEAT_PULSE_SECS_MAX);
    heatPulseExtractionSecs = constrain((double)(doc["heatPulseExtractionSecs"] | heatPulseExtractionSecs), 0.0, HEAT_PULSE_SECS_MAX);
    heatPulseLeadSecs       = constrain((double)(doc["heatPulseLeadSecs"] | heatPulseLeadSecs), 0.0, HEAT_PULSE_LEAD_SECS_MAX);
    heatFlowPercent         = constrain((double)(doc["heatFlowPercent"] | heatFlowPercent), 0.0, HEAT_FLOW_PERCENT_MAX);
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

static cfgfile::FileState stateOnCard(const char *path) {
  char full[32];
  snprintf(full, sizeof(full), SD_MOUNT "%s", path);
  struct stat st;
  errno = 0;
  bool ok = stat(full, &st) == 0;
  bool noSuchFile = !ok && errno == ENOENT;
  DIR *root = ok ? nullptr : opendir(SD_MOUNT "/");
  if (root) closedir(root);
  return cfgfile::fileState(ok, noSuchFile, root != nullptr);
}

cfgfile::FileState configFind(const char *&path) {
  path = CONFIG_PATH;
  cfgfile::FileState s = stateOnCard(path);
  if (s != cfgfile::MISSING) return s;
  path = CONFIG_TMP_PATH;
  return stateOnCard(path);
}

cfgfile::FileState configRestoreTmp() {
  const char *path;
  cfgfile::FileState s = configFind(path);
  if (s != cfgfile::PRESENT || path == CONFIG_PATH) return s;
  bool ok = SD.rename(CONFIG_TMP_PATH, CONFIG_PATH);
  Log.printf("[cfg] config.json missing: config.tmp %s\n", ok ? "restored as config.json" : "could not be renamed");
  return ok ? cfgfile::PRESENT : cfgfile::SD_UNSURE;
}

ConfigWrite configReplace(const JsonDocument &doc, cfgfile::FileState whenRead) {
  if (doc.overflowed()) return CONFIG_WRITE_FAILED;
  if (whenRead == cfgfile::SD_UNSURE || configRestoreTmp() != whenRead) return CONFIG_SD_UNSURE;
  size_t want = measureJsonPretty(doc);
  File out = SD.open(CONFIG_TMP_PATH, FILE_WRITE);
  if (!out) return CONFIG_WRITE_FAILED;
  size_t wrote = serializeJsonPretty(doc, out);
  out.close();
  File check = SD.open(CONFIG_TMP_PATH, FILE_READ);
  size_t onCard = check ? check.size() : 0;
  if (check) check.close();
  if (wrote != want || onCard != want) {
    SD.remove(CONFIG_TMP_PATH);
    return CONFIG_WRITE_FAILED;
  }
  if (whenRead == cfgfile::PRESENT && !SD.remove(CONFIG_PATH)) return CONFIG_WRITE_FAILED;
  return SD.rename(CONFIG_TMP_PATH, CONFIG_PATH) ? CONFIG_WRITTEN : CONFIG_WRITE_FAILED;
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
  if (configRestoreTmp() != cfgfile::PRESENT) { Log.println("[cfg] recipe not saved: config.json missing or SD error"); return; }
  File in = SD.open(CONFIG_PATH, FILE_READ);
  if (!in) { Log.println("[cfg] recipe not saved: no config.json"); return; }
  DeserializationError err = deserializeJson(doc, in);
  in.close();
  if (err) { Log.printf("[cfg] recipe not saved: config.json unreadable (%s)\n", err.c_str()); return; }

  for (JsonPairConst kv : recipe.as<JsonObjectConst>()) doc[kv.key()] = kv.value();
  doc.remove("profile");
  if (doc.overflowed()) { Log.println("[cfg] recipe not saved: config.json too large"); return; }
  if (configReplace(doc, cfgfile::PRESENT) != CONFIG_WRITTEN) {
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
  Log.printf("[cfg] heat pulses: %.1f s at the start, %.1f s from %.1f s before extraction | flow heat %.0f%%\n", heatPulseStartSecs, heatPulseExtractionSecs, heatPulseLeadSecs, heatFlowPercent);
  Log.printf("[cfg] shot: preinfusion %ds @ %d bar, bloom %ds, extraction %d bar, target %.0f g (-%.0f g)\n",
                preinftime, PrePressureSetpoint, bloomtime, pressuresetpoint, targetWeight, weightOffset);
  if (profileOn) Log.printf("[cfg] profile '%s' (%d phases) replaces the recipe above\n", activeProfile.name, activeProfile.nPhases);
}
