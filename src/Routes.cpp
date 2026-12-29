#include "Routes.h"

#include <atomic>
#include <functional>
#include <memory>

#include <Arduino.h>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <SD.h>

#include "BleLink.h"
#include "BlePolicy.h"
#include "BleScale.h"
#include "BuildOptions.h"
#include "ConfigFile.h"
#include "Diagnostics.h"
#include "Heater.h"
#include "LoadCell.h"
#include "LoopBridge.h"
#include "ProfileStore.h"
#include "Profiles.h"
#include "Pump.h"
#include "Replay.h"
#include "Shot.h"
#include "Steam.h"
#include "Storage.h"
#include "WifiLink.h"
#include "WifiReply.h"
#include "WebLog.h"

using comm::Request;
using comm::Response;

unsigned long lastWifiPagePollAt = 0;

static Response text(int status, const String &body, const char *type = "text/plain") {
  Response r;
  r.status = status;
  r.type = type;
  r.body.assign(body.c_str(), body.length());
  return r;
}

static Response json(JsonDocument &doc) {
  Response r;
  r.type = "application/json";
  size_t n = measureJson(doc);
  r.body.resize(n + 1);
  serializeJson(doc, &r.body[0], n + 1);
  r.body.resize(n);
  return r;
}

static Response busy() { return text(503, "busy"); }

static Response inLoop(std::function<Response()> fn) {
  Response r;
  if (!runInLoop([&] { r = fn(); })) return busy();
  return r;
}

static Response fileResponse(const String &path, const char *type) {
  Response r;
  r.type = type;
  r.file = path.c_str();
  return r;
}

static String argStr(const Request &req, const char *name) { return String(req.arg(name).c_str()); }

static bool endsWith(const std::string &s, const char *suffix) {
  size_t n = strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

static const char *contentTypeFor(const std::string &path) {
  if (endsWith(path, ".html")) return "text/html";
  if (endsWith(path, ".css"))  return "text/css";
  if (endsWith(path, ".js"))   return "application/javascript";
  if (endsWith(path, ".png"))  return "image/png";
  if (endsWith(path, ".jpg"))  return "image/jpeg";
  if (endsWith(path, ".ico"))  return "image/x-icon";
  if (endsWith(path, ".json")) return "application/json";
  return "text/plain";
}

Response staticFile(const std::string &path) {
  std::string p = path;
  if (endsWith(p, "/")) p += "index.html";
  Response r;
  r.type = contentTypeFor(p);
  r.file = p;
  return r;
}

static Response handleRoot(const Request &) {
  bool app;
  {
    SdLock lock;
    app = SD.exists("/app.html");
  }
  return fileResponse(app ? "/app.html" : "/index.html", "text/html");
}

static bool readWhole(const char *path, std::string &out) {
  File f = SD.open(path);
  if (!f) return false;
  size_t n = f.size();
  out.resize(n);
  bool ok = f.read((uint8_t *)&out[0], n) == n;
  f.close();
  return ok;
}

static Response configInUse() {
  StaticJsonDocument<512> doc;
  bool read = runInLoop([&] {
    doc["ssid"] = ssid.c_str();
    doc["password"] = password.c_str();
    doc["Kp"] = Kp;
    doc["Ki"] = Ki;
    doc["Kd"] = Kd;
    doc["setpoint"] = setpointBoot - offset;
    doc["offset"] = offset;
    doc["targetWeight"] = targetWeight;
    doc["weightOffset"] = weightOffset;
    doc["steamSetpoint"] = steamSetpoint - offset;
    doc["heatPulseStartSecs"] = heatPulseStartSecs;
    doc["heatPulseExtractionSecs"] = heatPulseExtractionSecs;
    doc["heatPulseLeadSecs"] = heatPulseLeadSecs;
    doc["heatFlowPercent"] = heatFlowPercent;
    doc["PIDonly"] = PIDonly;
    doc["bleScale"] = (bool)bleScaleOn;
    doc["weightStop"] = (bool)weightStopOn;
    doc["bluetoothOnlyAfterS"] = bluetoothOnlyAfterS;
  });
  return read ? json(doc) : busy();
}

static Response handleGetConfig(const Request &) {
  {
    SdLock lock;
    const char *path;
    cfgfile::FileState found = configFind(path);
    if (found == cfgfile::SD_UNSURE) return text(503, "SD error, config.json not read");
    if (found == cfgfile::PRESENT) {
      Response r;
      r.type = "application/json";
      if (!readWhole(path, r.body)) return text(503, "SD error, config.json not read");
      return r;
    }
  }
  return configInUse();
}

static bool applyAndVoidPendingRecipeWrite(const std::function<void()> &apply) {
  return runInLoop([&] {
    apply();
    configApplied();
  });
}

static Response handleSaveConfig(const Request &req) {
  StaticJsonDocument<1024> doc;

  if (deserializeJson(doc, req.body.data(), req.body.size())) return text(400, "Invalid JSON");
  if (doc.containsKey("bluetoothOnlyAfterS")) {
    if (!doc["bluetoothOnlyAfterS"].is<long>()) return text(400, "bluetoothOnlyAfterS must be an integer");
    doc["bluetoothOnlyAfterS"] = blepolicy::clampBluetoothOnlyAfterS(doc["bluetoothOnlyAfterS"].as<long>());
  }

  bool fixed = false;
  float newOffset, newKp, newKi, newKd, newTarget, newWOffset, newSet, newSteam, newPulseStart, newPulseExtraction, newPulseLead, newFlowHeat;
  bool read = runInLoop([&] {
    newOffset  = cfgValue(doc, "offset",        0,  15,   8, offset, fixed);
    newKp      = cfgValue(doc, "Kp",            0, 500,  75, Kp, fixed);
    newKi      = cfgValue(doc, "Ki",            0, 200,   3, Ki, fixed);
    newKd      = cfgValue(doc, "Kd",            0, 200,  40, Kd, fixed);
    newTarget  = cfgValue(doc, "targetWeight",  0, TARGET_WEIGHT_MAX,  36, targetWeight, fixed);
    newWOffset = cfgValue(doc, "weightOffset",  0,  10,   1, weightOffset, fixed);
    newSet     = cfgValue(doc, "setpoint",      0, 100,  90, setpointBoot - offset, fixed);
    newSteam   = cfgValue(doc, "steamSetpoint", 0, 150, 135, steamSetpoint - offset, fixed);
    newPulseStart      = cfgValue(doc, "heatPulseStartSecs",      0, HEAT_PULSE_SECS_MAX, 1, heatPulseStartSecs, fixed);
    newPulseExtraction = cfgValue(doc, "heatPulseExtractionSecs", 0, HEAT_PULSE_SECS_MAX, 2, heatPulseExtractionSecs, fixed);
    newPulseLead       = cfgValue(doc, "heatPulseLeadSecs",       0, HEAT_PULSE_LEAD_SECS_MAX, 0, heatPulseLeadSecs, fixed);
    newFlowHeat        = cfgValue(doc, "heatFlowPercent",         0, HEAT_FLOW_PERCENT_MAX, 80, heatFlowPercent, fixed);

    if (!doc.containsKey("pressure"))    doc["pressure"]    = pressuresetpoint;
    if (!doc.containsKey("preinfusion")) doc["preinfusion"] = preinftime;
    if (!doc.containsKey("prePressure")) doc["prePressure"] = PrePressureSetpoint;
    if (!doc.containsKey("bloom"))       doc["bloom"]       = bloomtime;
    doc["profileId"] = profileOn ? activeProfileId : "";
  });
  if (!read) return busy();

  ConfigDoc merged;
  if (!merged.capacity()) return busy();
  cfgfile::FileState found;
  {
    SdLock lock;
    found = configRestoreTmp();
    if (found == cfgfile::SD_UNSURE) return text(503, "SD error, nothing saved");
    if (found == cfgfile::PRESENT) {
      File in = SD.open(CONFIG_PATH, FILE_READ);
      if (!in) return text(503, "config.json unreadable, nothing saved");
      DeserializationError e = deserializeJson(merged, in);
      in.close();
      if (e || !merged.is<JsonObject>()) return text(503, "config.json unreadable, nothing saved");
    }
  }
  bool postedEmpty = !*(doc["ssid"] | ""), stored = *(merged["ssid"] | "");
  switch (cfgfile::checkSsid(found, stored, ssid.length() > 0, doc.containsKey("ssid"), postedEmpty)) {
    case cfgfile::SSID_OK: break;
    case cfgfile::SSID_EMPTY: return text(400, "Empty SSID, nothing saved");
    case cfgfile::SSID_WOULD_BE_LOST: return text(503, "config.json missing and no SSID sent, nothing saved");
  }
  if (!merged.is<JsonObject>()) merged.to<JsonObject>();
  for (JsonPairConst kv : doc.as<JsonObjectConst>()) merged[kv.key()] = kv.value();
  merged.remove("profile");
  for (const char *old : {"shotBoost", "shotBoostSecs", "shotBoostLeadSecs"}) merged.remove(old);
  if (!merged["bluetoothOnlyAfterS"].is<long>()) merged["bluetoothOnlyAfterS"] = bluetoothOnlyAfterS;
  if (merged.overflowed()) return text(500, "Config too large");

  bool applied = applyAndVoidPendingRecipeWrite([&] {
    Kp = newKp;
    Ki = newKi;
    Kd = newKd;
    myPID.SetTunings(Kp, Ki, Kd);

    offset        = newOffset;
    targetWeight  = newTarget;
    weightOffset  = newWOffset;
    setpointBoot  = newSet + offset;
    steamSetpoint = newSteam + offset;
    setpoint      = steamMode ? steamSetpoint : brewSetpoint();
    heatPulseStartSecs = newPulseStart;
    heatPulseExtractionSecs = newPulseExtraction;
    heatPulseLeadSecs = newPulseLead;
    heatFlowPercent = newFlowHeat;
    PIDonly       = merged["PIDonly"] | PIDonly;
    bleScaleOn    = merged["bleScale"] | true;
    weightStopOn  = merged["weightStop"] | true;
  });
  if (!applied) return busy();

  {
    SdLock lock;
    switch (configReplace(merged, found)) {
      case CONFIG_WRITTEN: break;
      case CONFIG_SD_UNSURE: return text(503, "SD error, in use until power-off but not saved");
      case CONFIG_WRITE_FAILED: return text(500, "Write failed");
    }
  }

  Log.println(fixed ? "Config saved (some values reset to defaults)" : "Config saved");
  String reply = fixed ? "Saved (some values reset to defaults)" : "Saved";
  int after = blepolicy::clampBluetoothOnlyAfterS(merged["bluetoothOnlyAfterS"] | 0L);
  if (after != bluetoothOnlyAfterS) {
    Log.printf("[cfg] Bluetooth only after %d s (0 = off) from the next power-up\n", after);
    reply += "; the Bluetooth switch changes after a restart";
  }
  return text(200, reply);
}

static Response handleApplyTheme(const Request &req) {
  if (!req.hasArg("name")) return text(400, "No theme specified");

  String themeName = argStr(req, "name");
  if (!themeName.endsWith(".css")) return text(400, "Invalid theme file");

  String sourcePath = "/" + themeName;
  String targetPath = "/global.css";
  SdLock lock;
  if (!SD.exists(sourcePath)) return text(404, "Theme not found");

  File sourceFile = SD.open(sourcePath, FILE_READ);
  if (!sourceFile) return text(500, "Failed to open theme file");

  if (SD.exists(targetPath)) SD.remove(targetPath);

  File targetFile = SD.open(targetPath, FILE_WRITE);
  if (!targetFile) {
    sourceFile.close();
    return text(500, "Failed to create global.css");
  }
  while (sourceFile.available()) targetFile.write(sourceFile.read());
  sourceFile.close();
  targetFile.close();

  File themeFile = SD.open("/currentTheme.txt", FILE_WRITE);
  if (themeFile) {
    themeFile.print(themeName);
    themeFile.close();
  }
  return text(200, "OK");
}

static Response handleGetCurrentTheme(const Request &) {
  SdLock lock;
  if (!SD.exists("/currentTheme.txt")) return text(200, "None");
  File file = SD.open("/currentTheme.txt");
  if (!file) return text(500, "Error");
  String theme = file.readString();
  file.close();
  return text(200, theme);
}

static Response handleListFiles(const Request &) {
  SdLock lock;
  File root = SD.open("/");
  if (!root || !root.isDirectory()) return text(500, "[]", "application/json");

  String json = "[";
  File file = root.openNextFile();
  bool first = true;
  while (file) {
    if (!first) json += ",";
    json += "{\"name\":\"" + String(file.name()) + "\",\"size\":" + String(file.size()) + "}";
    first = false;
    file = root.openNextFile();
  }
  json += "]";
  return text(200, json, "application/json");
}

static Response handleDelete(const Request &req) {
  if (!req.hasArg("name")) return text(400, "Missing 'name' argument");

  String filename = argStr(req, "name");
  if (!filename.startsWith("/")) filename = "/" + filename;

  SdLock lock;
  if (!SD.exists(filename)) return text(404, "File Not Found");
  if (SD.remove(filename)) return text(200, "File deleted successfully");
  return text(500, "Failed to delete file");
}

static Response handleAdjust(const Request &req) {
  crumbRequest(req.path.c_str());
  std::string var = req.arg("var");
  int val = atol(req.arg("val").c_str());
  bool absSet = req.arg("abs") == "1";
  float fval = atof(req.arg("val").c_str());
  auto next = [&](double cur) { return absSet ? (double)fval : cur + val; };
  auto nextInt = [&](int cur) { return absSet ? (int)lroundf(fval) : cur + val; };

  return inLoop([&] {
    bool recipe = var == "preinftime" || var == "bloomtime" || var == "setpoint" ||
                  var == "pressuresetpoint" || var == "targetweight" || var == "weightoffset" ||
                  var == "prepressure";
    if (recipe) recipeChanged();

    if (var == "preinftime") {
      preinftime = constrain(nextInt(preinftime), 0, 20);
      pumppower = basePumpPowerForSetpoint(PrePressureSetpoint);
    }
    else if (var == "bloomtime") {
      bloomtime = constrain(nextInt(bloomtime), 0, 20);
    }
    else if (var == "Pause") {
      pump.setBrightness(0);
    }
    else if (var == "Resume") {
      pump.setBrightness(pumppower);
    }
    else if (var == "setpoint") {
      setpointBoot = constrain(absSet ? (double)lroundf(fval) + offset : setpointBoot + val, 10 + offset, 96 + offset);
      setpoint = brewSetpoint();
      steamMode = false;
    }
    else if (var == "steam") {
      setpoint = steamSetpoint;
      if (!steamMode) bumpChangeCounter();
      steamMode = true;
    }
    else if (var == "stopsteam") {
      setpoint = brewSetpoint();
      if (steamMode) bumpChangeCounter();
      steamMode = false;
    }
    else if (var == "pressuresetpoint") {
      pressuresetpoint = constrain(nextInt(pressuresetpoint), 3, 13);
      pumppower = basePumpPowerForSetpoint(pressuresetpoint);
    }
    else if (var == "targetweight") {
      targetWeight = constrain(next(targetWeight), 0, TARGET_WEIGHT_MAX);
    }
    else if (var == "weightoffset") {
      weightOffset = constrain(next(weightOffset), 0, 20);
    }
    else if (var == "prepressure") {
      PrePressureSetpoint = constrain(nextInt(PrePressureSetpoint), 1, 9);
    }
    else if (var == "tare") {
      tareRequested = true;
      loadCellTareRequested = true;
    }
    return text(200, "OK");
  });
}

static Response handleTemp(const Request &req) {
  crumbRequest(req.path.c_str());
  return inLoop([] {
    StaticJsonDocument<128> doc;
    doc["temp"] = input - offset;
    doc["setpoint"] = setpoint - offset;
    doc["pressure"] = currentPressure;
    return json(doc);
  });
}

static Response handleGetValues(const Request &req) {
  crumbRequest(req.path.c_str());
  bool viaBle = req.viaBle;
  return inLoop([viaBle] {
    if (!viaBle) lastWifiPagePollAt = millis();

    StaticJsonDocument<1024> doc;
    doc["setpoint"] = int((steamMode ? setpoint : setpointBoot) - offset);
    doc["steamMode"] = (bool)steamMode;
    doc["preinftime"] = preinftime;
    doc["bloomtime"] = bloomtime;
    doc["pressure"] = currentPressure;
    doc["pumppower"] = pumppower;
    doc["pressuresetpoint"] = int(pressuresetpoint);
    doc["actime"] = shotSeconds;
    doc["temp"] = input - offset;
    doc["Kp"] = Kp;
    doc["Ki"] = Ki;
    doc["Kd"] = Kd;
    doc["brewTemp"] = brewTemp;
    doc["steamSetpoint"] = steamSetpoint;
    if (scaleConnected) {
      doc["weight"] = scaleWeight;
      doc["scaleOn"] = true;
      doc["scaleBattery"] = (int)scaleBattery;
      doc["scaleName"] = scaleDeviceName;
    } else if (loadCellValid) {
      doc["weight"] = loadCellWeight;
      doc["scaleOn"] = true;
    } else {
      doc["weight"] = 0;
      doc["scaleOn"] = false;
    }
    doc["targetweight"] = targetWeight;
    doc["weightoffset"] = weightOffset;
    doc["prepressure"] = PrePressureSetpoint;
    doc["bleScale"] = (bool)bleScaleOn;
    unsigned long now = millis(), scaleAt = scaleSearchStartMs();
    if (!scaleBleStarted && !scaleSearchRequested && now < scaleAt) doc["scaleWaitS"] = (scaleAt - now) / 1000;
    doc["weightStop"] = weightStopOn;
    long wifiOff = wifiOffInS();
    if (wifiOff != kWifiOffNever) doc["wifiOffInS"] = wifiOff;
    doc["profile"] = profileOn ? activeProfile.name : "";
    doc["profileId"] = profileOn ? activeProfileId : "";
    doc["manual"] = manualOn;
    doc["manualBar"] = manualBar;
    doc["shotMs"] = shotRecording() ? (millis() - acDetectedTime) : 0;
    doc["running"] = shotPumpRunning();
    doc["pressureTarget"] = shotPressureTarget();
    const prof::Profile *shown = replayMode() == REPLAY_PROFILE ? &replayProfile() : profileOn ? &activeProfile : nullptr;
    if (shown) {
      doc["profileTarget"] = shotTarget();
      doc["phases"] = shown->nPhases;
      int ph = shotRecording() ? profileRunner.phase() : -1;
      doc["phase"] = ph;
      if (ph >= 0 && ph < shown->nPhases) doc["phaseName"] = shown->phases[ph].name;
    }
    if (replayArmed()) doc["replay"] = replayLabel();
    return json(doc);
  });
}

static Response handleCorsPreflight(const Request &) {
  Response r;
  r.status = 204;
  r.type = "";
  return r;
}

static Response handleProfiles(const Request &req) {
  crumbRequest(req.path.c_str());
  String list;
  profstore::list(list);
  char active[sizeof(activeProfileId)];
  if (!runInLoop([&] { strlcpy(active, profileOn ? activeProfileId : "", sizeof(active)); })) return busy();
  String out = "{\"active\":\"";
  out += active;
  out += "\",\"profiles\":";
  out += list;
  out += "}";
  return text(200, out, "application/json");
}

static Response handleProfile(const Request &req) {
  crumbRequest(req.path.c_str());
  String id = argStr(req, "id");
  if (!profstore::validId(id.c_str())) return text(400, "Invalid id");
  return fileResponse(String(profstore::DIR) + "/" + id + ".json", "application/json");
}

static Response handleSaveProfile(const Request &req) {
  bool shot;
  char active[sizeof(activeProfileId)];
  if (!runInLoop([&] {
        shot = acDetected;
        strlcpy(active, profileOn ? activeProfileId : "", sizeof(active));
      }))
    return busy();
  if (shot) return text(409, "A shot is running");
  if (req.body.size() > 16000) return text(413, "Too large");
  DynamicJsonDocument doc(profstore::DOC_SIZE);
  if (!doc.capacity()) return text(500, "Out of memory");
  DeserializationError e = deserializeJson(doc, req.body.data(), req.body.size());
  if (e) return text(400, String("Invalid JSON: ") + e.c_str());
  JsonObjectConst o = doc.as<JsonObjectConst>();
  if (o.isNull()) return text(400, "Body must be a JSON object");
  String err = profstore::save(o);
  if (err.length()) return text(400, err);
  const char *id = o["id"];
  Log.printf("[profile] %s saved\n", id);
  bumpChangeCounter();
  if (strcmp(id, active)) return text(200, "OK");
  std::unique_ptr<prof::Profile> p(new prof::Profile);
  String loadErr = profstore::load(id, *p);
  return inLoop([&] {
    if (!profileOn || strcmp(id, activeProfileId)) return text(200, "OK");
    if (loadErr.length()) Log.printf("[profile] %s not loaded: %s\n", id, loadErr.c_str());
    else if (acDetected) Log.printf("[profile] %s saved during a shot, reload it to use the changes\n", id);
    else useProfile(id, *p);
    return text(200, "OK");
  });
}

static Response handleDeleteProfile(const Request &req) {
  bool shot;
  if (!runInLoop([&] { shot = acDetected; })) return busy();
  if (shot) return text(409, "A shot is running");
  std::string id = req.arg("id");
  if (!profstore::validId(id.c_str())) return text(400, "Invalid id");
  if (!profstore::remove(id.c_str())) return text(404, "Profile not found");
  Log.printf("[profile] %s deleted\n", id.c_str());
  bumpChangeCounter();
  return inLoop([&] {
    if (profileOn && id == activeProfileId) {
      selectProfile("");
      recipeChanged();
    }
    return text(200, "OK");
  });
}

static Response handleSelectProfile(const Request &req) {
  crumbRequest(req.path.c_str());
  String id = argStr(req, "id");
  std::unique_ptr<prof::Profile> p;
  String loadErr;
  if (id.length()) {
    p.reset(new prof::Profile);
    loadErr = profstore::load(id.c_str(), *p);
  }
  return inLoop([&] {
    if (acDetected) return text(409, "A shot is running");
    if (loadErr.length()) {
      Log.printf("[profile] %s not loaded: %s\n", id.c_str(), loadErr.c_str());
      return text(400, loadErr);
    }
    if (p) useProfile(id.c_str(), *p);
    else selectProfile("");
    recipeChanged();
    return text(200, "OK");
  });
}

static Response handleManual(const Request &req) {
  crumbRequest(req.path.c_str());
  return inLoop([&] {
    if (req.hasArg("bar")) {
      float b = atof(req.arg("bar").c_str());
      if (!isnan(b)) manualBar = constrain(b, 0.0f, MANUAL_MAX_BAR);
    }
    if (req.hasArg("on")) manualRequest(req.arg("on") == "1");
    char out[48];
    snprintf(out, sizeof(out), "{\"on\":%s,\"bar\":%.2f}", manualOn ? "true" : "false", manualBar);
    return text(200, out, "application/json");
  });
}

static Response handleReplay(const Request &req) {
  crumbRequest(req.path.c_str());
  bool cancel = req.method == comm::POST || req.arg("cancel") == "1";
  bool shot;
  if (!runInLoop([&] {
        shot = acDetected;
        if (!shot && cancel) replayCancel();
      }))
    return busy();
  if (shot) return text(409, "A shot is running");
  if (req.method == comm::GET) return text(200, "OK");
  String err = replayParse(req.body.data(), req.body.size());
  if (err.length()) {
    Log.printf("[replay] rejected: %s\n", err.c_str());
    return text(400, err);
  }
  return inLoop([] {
    if (acDetected) return text(409, "A shot is running");
    replayCommit();
    return text(200, "OK");
  });
}

static Response handleScaleSearch(const Request &req) {
  crumbRequest(req.path.c_str());
  if (!runInLoop([] { scaleSearchRequested = true; })) return busy();
  return text(200, "ok");
}

static Response handlePressure(const Request &req) {
  crumbRequest(req.path.c_str());
  return inLoop([] { return text(200, String(currentPressure, 2)); });
}

static Response handleLogData(const Request &req) {
  crumbRequest(req.path.c_str());
  uint32_t from = strtoul(req.arg("from").c_str(), nullptr, 10);
  uint32_t dropped = 0;
  Response r;
  uint32_t next = Log.readSince(from, r.body, dropped);
  r.headers = {
    {"Cache-Control", "no-store"},
    {"X-Log-Next", std::to_string(next)},
    {"X-Log-Boot", std::to_string(logBootId)},
    {"X-Log-Dropped", std::to_string(dropped)},
    {"X-Log-Status", dbgStatusOn ? "1" : "0"},
    {"X-Log-Uptime", std::to_string(millis() / 1000)},
  };
  return r;
}

static Response handleLogStatus(const Request &req) {
  bool on = req.arg("on") == "1";
  if (!runInLoop([&] { dbgStatusOn = on; })) return busy();
  Log.printf("[log] status line %s\n", on ? "on" : "off");
  return text(200, on ? "1" : "0");
}

static Response handleSteamTest(const Request &req) {
  char out[48];
  bool ran = runInLoop([&] {
    if (req.hasArg("p")) {
      bool pulses = req.hasArg("on") && req.hasArg("every") && req.hasArg("n");
      steamTestCommand(atol(req.arg("p").c_str()), pulses, atol(req.arg("on").c_str()),
                       atol(req.arg("every").c_str()), atol(req.arg("n").c_str()));
    }
    snprintf(out, sizeof(out), "{\"p\":%d,\"steam\":%s}", steamTestPowerNow(), inSteamMode() ? "true" : "false");
  });
  if (!ran) return busy();
  Response r = text(200, out, "application/json");
  r.headers.push_back({"Access-Control-Allow-Origin", "*"});
  return r;
}

static Response handleSetTime(const Request &req) {
  uint32_t epoch = strtoul(req.arg("epoch").c_str(), nullptr, 10);
  return inLoop([&] {
    if (epoch > 1700000000) ShotRecorder::setClock(epoch);
    return text(200, ShotRecorder::clockValid() ? "1" : "0");
  });
}

#if SHOT_TEST
static Response handleShotTest(const Request &) {
  return inLoop([] {
    ShotRecipe r{93, 9, 8, 3, 0, 36, 4};
    r.replayOf = NOT_A_REPLAY;
    shotRec.start(r, nullptr, nullptr);
    for (uint32_t t = 0; t <= 30000; t += 250) {
      float w = t < 8000 ? 0 : min(36.0f, (t - 8000) / 1000.0f * 1.7f);
      float p = t < 8000 ? 3.0f : 9.0f;
      shotRec.sample(t, w, p, 93.0f + (t % 3000) / 3000.0f, t < 27000 ? 200 : 0,
                     t < 8000 ? 3.0f : 9.0f, 0);
      if (t == 27000) shotRec.pumpStopped(t);
    }
    shotRec.finish(30000);
    return text(200, "ok");
  });
}
#endif

#if SELFTEST_STALL
static Response handleSelftestStall(const Request &req) {
  uint32_t ms = constrain(atol(req.arg("ms").c_str()), 0L, 8000L);
  testStallMs = ms;
  return text(200, String(ms));
}
#endif

static Response handleWifi(const Request &req) {
  bool on = req.arg("on") == "1";
  bool restart = req.viaBle && on;
  if (restart && acDetected) return text(409, "A shot is running");
  if (restart) requestRestartIntoWifi();
  comm::WifiReply w = comm::wifiReply(req.viaBle, on, bluetoothOnlyEnabled(), bluetoothOnlyAfterS);
  if (w.status == 403) return text(403, "Bluetooth only");
  if (w.status != 200) return text(w.status, "on=1 expected");
  return text(200, String("{\"wifiOffInS\":") + w.offInS + "}", "application/json");
}

enum : uint8_t { M_GET = 1, M_POST = 2, M_OPTIONS = 4, M_ANY = 7 };

struct RouteEntry {
  const char *path;
  uint8_t methods;
  bool cors;
  Response (*fn)(const Request &);
};

static const RouteEntry ROUTES[] = {
  {"/",                M_GET,     false, handleRoot},
  {"/getConfig",       M_GET,     false, handleGetConfig},
  {"/saveConfig",      M_POST,    false, handleSaveConfig},
  {"/profiles",        M_GET,     true,  handleProfiles},
  {"/profile",         M_GET,     true,  handleProfile},
  {"/profile",         M_POST,    true,  handleSaveProfile},
  {"/profile",         M_OPTIONS, true,  handleCorsPreflight},
  {"/deleteProfile",   M_GET,     true,  handleDeleteProfile},
  {"/selectProfile",   M_GET,     true,  handleSelectProfile},
  {"/manual",          M_GET,     true,  handleManual},
  {"/replay",          M_GET | M_POST, true, handleReplay},
  {"/replay",          M_OPTIONS, true,  handleCorsPreflight},
  {"/applyTheme",      M_GET,     false, handleApplyTheme},
  {"/getCurrentTheme", M_GET,     false, handleGetCurrentTheme},
  {"/adjust",          M_ANY,     false, handleAdjust},
  {"/temp",            M_ANY,     false, handleTemp},
  {"/getValues",       M_ANY,     false, handleGetValues},
  {"/scaleSearch",     M_POST,    false, handleScaleSearch},
  {"/pressure",        M_ANY,     false, handlePressure},
  {"/listFiles",       M_GET,     false, handleListFiles},
  {"/delete",          M_GET,     false, handleDelete},
  {"/logData",         M_GET,     false, handleLogData},
  {"/logStatus",       M_GET,     false, handleLogStatus},
  {"/steamtest",       M_GET,     false, handleSteamTest},
  {"/setTime",         M_GET,     false, handleSetTime},
  {"/wifi",            M_GET,     false, handleWifi},
#if SELFTEST_STALL
  {"/selftest/stall",  M_GET,     false, handleSelftestStall},
#endif
#if SHOT_TEST
  {"/shotTest",        M_GET,     false, handleShotTest},
#endif
};

static bool isShotFile(const std::string &path) { return path.compare(0, 7, "/shots/") == 0; }

bool isRoute(const std::string &path) {
  if (isShotFile(path)) return true;
  for (const RouteEntry &e : ROUTES)
    if (path == e.path) return true;
  return false;
}

static Response route(const Request &req) {
  uint8_t bit = req.method == comm::GET ? M_GET : req.method == comm::POST ? M_POST : M_OPTIONS;
  bool pathKnown = false;
  for (const RouteEntry &e : ROUTES) {
    if (req.path != e.path) continue;
    pathKnown = true;
    if (!(e.methods & bit)) continue;
    Response r = e.fn(req);
    if (e.cors) {
      r.headers.insert(r.headers.begin(), {
        {"Access-Control-Allow-Origin", "*"},
        {"Access-Control-Allow-Methods", "GET, POST, OPTIONS"},
        {"Access-Control-Allow-Headers", "Content-Type"},
        {"Access-Control-Allow-Private-Network", "true"},
      });
    }
    return r;
  }
  if (pathKnown || isShotFile(req.path)) return staticFile(req.path);
  return text(404, "File Not Found");
}

static std::atomic<SemaphoreHandle_t> handlersBusy{nullptr};

static SemaphoreHandle_t lazyHandlersLock() {
  SemaphoreHandle_t m = handlersBusy.load(std::memory_order_acquire);
  if (m) return m;
  SemaphoreHandle_t mine = xSemaphoreCreateMutex();
  if (!mine) return nullptr;
  if (handlersBusy.compare_exchange_strong(m, mine, std::memory_order_acq_rel)) return mine;
  vSemaphoreDelete(mine);
  return m;
}

Response serveRequest(const Request &req) {
  SemaphoreHandle_t lock = lazyHandlersLock();
  if (!lock) return text(503, "busy");
  xSemaphoreTake(lock, portMAX_DELAY);
  struct Release {
    SemaphoreHandle_t m;
    ~Release() { xSemaphoreGive(m); }
  } release{lock};
  return isRoute(req.path) ? route(req) : staticFile(req.path);
}
