#include "WebUi.h"

#include <ArduinoJson.h>
#include <SD.h>
#include <lwip/sockets.h>
#include <esp_partition.h>

#include "BleScale.h"
#include "BuildOptions.h"
#include "ConfigFile.h"
#include "Diagnostics.h"
#include "Heater.h"
#include "LoadCell.h"
#include "LogPage.h"
#include "ProfileStore.h"
#include "Profiles.h"
#include "Pump.h"
#include "Replay.h"
#include "Shot.h"
#include "Steam.h"
#include "WebLog.h"

WebServer server(80);
unsigned long lastPagePollAt = 0;

static void handleApplyTheme() {

    if (!server.hasArg("name")) {
        server.send(400, "text/plain", "No theme specified");
        return;
    }

    String themeName = server.arg("name");

    // Safety: block invalid names
    if (!themeName.endsWith(".css")) {
        server.send(400, "text/plain", "Invalid theme file");
        return;
    }

    String sourcePath = "/" + themeName;
    String targetPath = "/global.css";

    if (!SD.exists(sourcePath)) {
        server.send(404, "text/plain", "Theme not found");
        return;
    }

    // Open source file
    File sourceFile = SD.open(sourcePath, FILE_READ);

    if (!sourceFile) {
        server.send(500, "text/plain", "Failed to open theme file");
        return;
    }

    // Remove old global.css
    if (SD.exists(targetPath)) {
        SD.remove(targetPath);
    }

    // Create new global.css
    File targetFile = SD.open(targetPath, FILE_WRITE);

    if (!targetFile) {
        sourceFile.close();
        server.send(500, "text/plain", "Failed to create global.css");
        return;
    }

    // Copy file
    while (sourceFile.available()) {
        targetFile.write(sourceFile.read());
    }

    sourceFile.close();
    targetFile.close();

    server.send(200, "text/plain", "OK");

    File themeFile = SD.open("/currentTheme.txt", FILE_WRITE);

    if (themeFile) {
      themeFile.print(themeName);
      themeFile.close();
    }

}

static String getContentType(String filename) {
  if (filename.endsWith(".html")) return "text/html";
  if (filename.endsWith(".css"))  return "text/css";
  if (filename.endsWith(".js"))   return "application/javascript";
  if (filename.endsWith(".png"))  return "image/png";
  if (filename.endsWith(".jpg"))  return "image/jpeg";
  if (filename.endsWith(".ico"))  return "image/x-icon";
  if (filename.endsWith(".json")) return "application/json";
  return "text/plain";
}

// WebServer::streamFile can hold loop() for 10 s per stalled write (the core retries a
// full socket ten times, 1 s each).
static const uint32_t FILE_SEND_BUDGET_MS = 3000;

static void streamFileWithin(File &file, const String &contentType) {
  server.setContentLength(file.size());
  server.send(200, contentType, "");
  WiFiClient client = server.client();
  int fd = client.fd();
  uint8_t buf[1436];
  uint32_t start = millis();
  size_t left = file.size();
  while (left && fd >= 0) {
    int n = file.read(buf, min(left, sizeof(buf)));
    if (n <= 0) break;
    int sent = 0;
    while (sent < n) {
      if (millis() - start > FILE_SEND_BUDGET_MS) {
        Log.printf("[http] %s: client too slow, dropped after %lu ms (%u bytes left)\n", server.uri().c_str(),
                   (unsigned long)(millis() - start), (unsigned)(left - sent));
        client.stop();
        return;
      }
      int r = ::send(fd, buf + sent, n - sent, MSG_DONTWAIT);
      if (r > 0) { sent += r; continue; }
      if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { client.stop(); return; }
      delay(2);
    }
    left -= n;
  }
  uint32_t took = millis() - start;
  if (took > 500) Log.printf("[http] %s: %u bytes took %lu ms\n", server.uri().c_str(), (unsigned)file.size(), (unsigned long)took);
}

static void handleFileRequest() {
  crumbRequest(server.uri().c_str());
  String path = server.uri();
  if (path.endsWith("/")) path += "index.html";

  String contentType = getContentType(path);

  crumb("http:sd open");
  File file = SD.open(path);
  crumb("http:sd stream");
  if (!file || file.isDirectory()) {
    server.send(404, "text/plain", "File Not Found");
    return;
  }

  streamFileWithin(file, contentType);
  file.close();
}

static void handleListFiles() {
  File root = SD.open("/");
  if (!root || !root.isDirectory()) {
    server.send(500, "application/json", "[]");
    return;
  }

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
  server.send(200, "application/json", json);
}

static void handleDelete() {
  if (!server.hasArg("name")) {
    server.send(400, "text/plain", "Missing 'name' argument");
    return;
  }

  String filename = server.arg("name");
  if (!filename.startsWith("/")) {
    filename = "/" + filename;
  }

  if (SD.exists(filename)) {
    if (SD.remove(filename)) {
      server.send(200, "text/plain", "File deleted successfully");
    } else {
      server.send(500, "text/plain", "Failed to delete file");
    }
  } else {
    server.send(404, "text/plain", "File Not Found");
  }
}

static void handleUpload() {
  static File uploadFile;
  HTTPUpload& upload = server.upload();

  if (upload.status == UPLOAD_FILE_START) {
    String filename = "/" + upload.filename;
    uploadFile = SD.open(filename, FILE_WRITE);
    if (!uploadFile) {
      Log.println("Failed to open file for writing");
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (uploadFile) {
      uploadFile.write(upload.buf, upload.currentSize);
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (uploadFile) {
      uploadFile.close();
      Log.println("Upload finished");
    }
  }
}

static void handleAdjust() {
  crumbRequest(server.uri().c_str());
  String var = server.arg("var");
  int val = server.arg("val").toInt();
  // abs=1: val is the new value (typed in the page) instead of a step
  bool absSet = server.arg("abs") == "1";
  float fval = server.arg("val").toFloat();
  auto next = [&](double cur) { return absSet ? (double)fval : cur + val; };
  auto nextInt = [&](int cur) { return absSet ? (int)lroundf(fval) : cur + val; };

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
    steamMode = true;
  }
  else if (var == "stopsteam") {
    setpoint = brewSetpoint();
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
  server.send(200, "text/plain", "OK");
}

static void handleTemp() {
  crumbRequest(server.uri().c_str());
  // Create JSON document
  StaticJsonDocument<128> doc;
  doc["temp"] = input - offset;
  doc["setpoint"] = setpoint - offset;
  doc["pressure"] = currentPressure;

  // Use a buffer to generate the JSON, then send it
  String response;
  serializeJson(doc, response);
  server.send(200, "application/json", response);
}

static void handleGetValues() {
  crumbRequest(server.uri().c_str());
  lastPagePollAt = millis();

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
  if (!scaleBleStarted && !scaleSearchRequested && millis() < WIFI_ONLY_MS)
    doc["scaleWaitS"] = (WIFI_ONLY_MS - millis()) / 1000;
  doc["weightStop"] = weightStopOn;
  doc["profile"] = profileOn ? activeProfile.name : "";
  doc["profileId"] = profileOn ? activeProfileId : "";
  doc["manual"] = manualOn;
  doc["manualBar"] = manualBar;
  doc["shotMs"] = acDetected ? (millis() - acDetectedTime) : 0;
  doc["running"] = shotPumpRunning();
  doc["pressureTarget"] = shotPressureTarget();
  const prof::Profile *shown = replayMode() == REPLAY_PROFILE ? &replayProfile() : profileOn ? &activeProfile : nullptr;
  if (shown) {
    doc["profileTarget"] = shotTarget();
    doc["phases"] = shown->nPhases;
    int ph = acDetected ? profileRunner.phase() : -1;
    doc["phase"] = ph;
    if (ph >= 0 && ph < shown->nPhases) doc["phaseName"] = shown->phases[ph].name;
  }
  if (replayArmed()) doc["replay"] = replayLabel();

  // Use a buffer to generate the JSON, then send it
  String response;
  serializeJson(doc, response);
  server.send(200, "application/json", response);
}

static void sendCors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.sendHeader("Access-Control-Allow-Private-Network", "true");
}

static void handleCorsPreflight() {
  sendCors();
  server.send(204);
}

static void handleProfiles() {
  crumbRequest(server.uri().c_str());
  sendCors();
  String list;
  profstore::list(list);
  String out = "{\"active\":\"";
  out += profileOn ? activeProfileId : "";
  out += "\",\"profiles\":";
  out += list;
  out += "}";
  server.send(200, "application/json", out);
}

static void handleProfile() {
  crumbRequest(server.uri().c_str());
  sendCors();
  String id = server.arg("id");
  if (!profstore::validId(id.c_str())) { server.send(400, "text/plain", "Invalid id"); return; }
  File f = SD.open(String(profstore::DIR) + "/" + id + ".json", FILE_READ);
  if (!f) { server.send(404, "text/plain", "Profile not found"); return; }
  streamFileWithin(f, "application/json");
  f.close();
}

static void handleSaveProfile() {
  sendCors();
  if (acDetected) { server.send(409, "text/plain", "A shot is running"); return; }
  const String &body = server.arg("plain");
  if (body.length() > 16000) { server.send(413, "text/plain", "Too large"); return; }
  DynamicJsonDocument doc(profstore::DOC_SIZE);
  if (!doc.capacity()) { server.send(500, "text/plain", "Out of memory"); return; }
  DeserializationError e = deserializeJson(doc, body);
  if (e) { server.send(400, "text/plain", String("Invalid JSON: ") + e.c_str()); return; }
  JsonObjectConst o = doc.as<JsonObjectConst>();
  if (o.isNull()) { server.send(400, "text/plain", "Body must be a JSON object"); return; }
  String err = profstore::save(o);
  if (err.length()) { server.send(400, "text/plain", err); return; }
  const char *id = o["id"];
  Log.printf("[profile] %s saved\n", id);
  if (profileOn && !strcmp(id, activeProfileId)) selectProfile(id);
  server.send(200, "text/plain", "OK");
}

static void handleDeleteProfile() {
  sendCors();
  if (acDetected) { server.send(409, "text/plain", "A shot is running"); return; }
  String id = server.arg("id");
  if (!profstore::validId(id.c_str())) { server.send(400, "text/plain", "Invalid id"); return; }
  if (!profstore::remove(id.c_str())) { server.send(404, "text/plain", "Profile not found"); return; }
  Log.printf("[profile] %s deleted\n", id.c_str());
  if (profileOn && id == activeProfileId) {
    selectProfile("");
    recipeChanged();
  }
  server.send(200, "text/plain", "OK");
}

static void handleSelectProfile() {
  crumbRequest(server.uri().c_str());
  sendCors();
  if (acDetected) { server.send(409, "text/plain", "A shot is running"); return; }
  String err = selectProfile(server.arg("id"));
  if (err.length()) { server.send(400, "text/plain", err); return; }
  recipeChanged();
  server.send(200, "text/plain", "OK");
}

static void handleManual() {
  crumbRequest(server.uri().c_str());
  sendCors();
  if (server.hasArg("bar")) {
    float b = server.arg("bar").toFloat();
    if (!isnan(b)) manualBar = constrain(b, 0.0f, MANUAL_MAX_BAR);
  }
  if (server.hasArg("on")) manualRequest(server.arg("on") == "1");
  char out[48];
  snprintf(out, sizeof(out), "{\"on\":%s,\"bar\":%.2f}", manualOn ? "true" : "false", manualBar);
  server.send(200, "application/json", out);
}

static void handleReplay() {
  crumbRequest(server.uri().c_str());
  sendCors();
  if (acDetected) { server.send(409, "text/plain", "A shot is running"); return; }
  if (server.method() == HTTP_GET) {
    if (server.arg("cancel") == "1") replayCancel();
    server.send(200, "text/plain", "OK");
    return;
  }
  String err = replayArm(server.arg("plain"));
  if (err.length()) {
    Log.printf("[replay] rejected: %s\n", err.c_str());
    server.send(400, "text/plain", err);
    return;
  }
  server.send(200, "text/plain", "OK");
}

static void handlePressure() {
  crumbRequest(server.uri().c_str());
  server.send(200, "text/plain", String(currentPressure, 2));
}

static void getCurrentTheme() {

    if (!SD.exists("/currentTheme.txt")) {
        server.send(200, "text/plain", "None");
        return;
    }

    File file = SD.open("/currentTheme.txt");

    if (!file) {
        server.send(500, "text/plain", "Error");
        return;
    }

    String theme = file.readString();

    file.close();

    server.send(200, "text/plain", theme);
}

// /logData?from=N -> log text written since N. The headers carry what the page needs
// to ask for the next chunk and to notice a reboot or a buffer overrun.
static void handleLogData() {
  crumbRequest(server.uri().c_str());
  uint32_t from = strtoul(server.arg("from").c_str(), nullptr, 10);
  uint32_t dropped = 0;
  String text;
  uint32_t next = Log.readSince(from, text, dropped);
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-Log-Next", String(next));
  server.sendHeader("X-Log-Boot", String(logBootId));
  server.sendHeader("X-Log-Dropped", String(dropped));
  server.sendHeader("X-Log-Status", dbgStatusOn ? "1" : "0");
  server.sendHeader("X-Log-Uptime", String(millis() / 1000));
  server.send(200, "text/plain", text);
}

static void handleSteamTest() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  if (server.hasArg("p")) {
    bool pulses = server.hasArg("on") && server.hasArg("every") && server.hasArg("n");
    steamTestCommand(server.arg("p").toInt(), pulses, server.arg("on").toInt(),
                     server.arg("every").toInt(), server.arg("n").toInt());
  }
  char out[48];
  snprintf(out, sizeof(out), "{\"p\":%d,\"steam\":%s}", steamTestPowerNow(), inSteamMode() ? "true" : "false");
  server.send(200, "application/json", out);
}

void setupServerRoutes() {

  server.on("/upload", HTTP_POST, []() {
    // This runs *after* handleUpload finishes
    server.sendHeader("Location", "/upload.html?success=1");
    server.send(303);
  }, handleUpload);

  server.on("/", HTTP_GET, []() {
    // app.html is the brew screen; the classic page stays at /index.html and is
    // the fallback on a card that has no app.html.
    File file = SD.open("/app.html");
    if (!file) file = SD.open("/index.html");
    if (!file) {
      server.send(500, "text/plain", "File not found");
      return;
    }
    streamFileWithin(file, "text/html");
    file.close();
  });

  server.on("/getConfig", HTTP_GET, []() {

    File file = SD.open("/config.json", FILE_READ);

    if (!file) {
      Log.println("Failed to open config.json");
      server.send(500, "text/plain", "Config not found");
      return;
    }

    streamFileWithin(file, "application/json");

    file.close();

  });

  server.on("/saveConfig", HTTP_POST, []() {

    StaticJsonDocument<1024> doc;

    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }

    // Check every value first (offset first, the temperatures depend on it)
    bool fixed = false;
    float newOffset  = cfgValue(doc, "offset",        0,  15,   8, offset, fixed);
    float newKp      = cfgValue(doc, "Kp",            0, 500,  75, Kp, fixed);
    float newKi      = cfgValue(doc, "Ki",            0, 200,   3, Ki, fixed);
    float newKd      = cfgValue(doc, "Kd",            0, 200,  40, Kd, fixed);
    float newTarget  = cfgValue(doc, "targetWeight",  0, TARGET_WEIGHT_MAX,  36, targetWeight, fixed);
    float newWOffset = cfgValue(doc, "weightOffset",  0,  10,   1, weightOffset, fixed);
    float newSet     = cfgValue(doc, "setpoint",      0, 100,  90, setpoint - offset, fixed);
    float newSteam   = cfgValue(doc, "steamSetpoint", 0, 150, 135, steamSetpoint - offset, fixed);
    float newBoost   = cfgValue(doc, "shotBoost",     0,  10,   5, shotBoostC, fixed);
    float newBoostS  = cfgValue(doc, "shotBoostSecs", 0,  60,  25, shotBoostSecs, fixed);

    // The config page does not send the recipe from the brew screen: keep it
    if (!doc.containsKey("pressure"))    doc["pressure"]    = pressuresetpoint;
    if (!doc.containsKey("preinfusion")) doc["preinfusion"] = preinftime;
    if (!doc.containsKey("prePressure")) doc["prePressure"] = PrePressureSetpoint;
    if (!doc.containsKey("bloom"))       doc["bloom"]       = bloomtime;
    doc["profileId"] = profileOn ? activeProfileId : "";
    doc.remove("profile");

    // Remove old config
    SD.remove("/config.json");

    File file = SD.open("/config.json", FILE_WRITE);

    if (!file) {
      server.send(500, "text/plain", "Write failed");
      return;
    }

    serializeJson(doc, file);
    file.close();

    // Apply the checked values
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
    shotBoostC    = newBoost;
    shotBoostSecs = (int)newBoostS;
    PIDonly       = doc["PIDonly"] | PIDonly;
    bleScaleOn    = doc["bleScale"] | true;
    weightStopOn  = doc["weightStop"] | true;

    Log.println(fixed ? "Config saved (some values reset to defaults)" : "Config saved");

    server.send(200, "text/plain", fixed ? "Saved (some values reset to defaults)" : "Saved");

  });

  server.on("/profiles", HTTP_GET, handleProfiles);
  server.on("/profile", HTTP_GET, handleProfile);
  server.on("/profile", HTTP_POST, handleSaveProfile);
  server.on("/profile", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/deleteProfile", HTTP_GET, handleDeleteProfile);
  server.on("/selectProfile", HTTP_GET, handleSelectProfile);
  server.on("/manual", HTTP_GET, handleManual);
  server.on("/replay", HTTP_POST, handleReplay);
  server.on("/replay", HTTP_GET, handleReplay);
  server.on("/replay", HTTP_OPTIONS, handleCorsPreflight);

  server.on("/applyTheme", HTTP_GET, handleApplyTheme);
  server.on("/getCurrentTheme", HTTP_GET, getCurrentTheme);
  server.on("/adjust", handleAdjust);
  server.on("/temp", handleTemp);
  server.on("/getValues", handleGetValues);
  server.on("/scaleSearch", HTTP_POST, []() {
    crumbRequest("/scaleSearch");
    scaleSearchRequested = true;
    server.send(200, "text/plain", "ok");
  });
  server.on("/pressure", handlePressure);
  server.on("/listFiles", HTTP_GET, handleListFiles);
  server.on("/delete", HTTP_GET, handleDelete);

  server.on("/log", HTTP_GET, []() {
    server.send_P(200, "text/html", LOG_PAGE);
  });
  server.on("/logData", HTTP_GET, handleLogData);
  server.on("/coredump", HTTP_GET, [] {
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (!p) { server.send(404, "text/plain", "no coredump partition"); return; }
    server.setContentLength(p->size);
    server.send(200, "application/octet-stream", "");
    static uint8_t chunk[1024];
    for (size_t off = 0; off < p->size; off += sizeof(chunk)) {
      esp_partition_read(p, off, chunk, sizeof(chunk));
      server.client().write(chunk, sizeof(chunk));
    }
  });
  server.on("/steamtest", HTTP_GET, handleSteamTest);
#if SHOT_TEST
  // Bench only (-DSHOT_TEST=1): a synthetic 30 s shot through the real recorder.
  server.on("/shotTest", HTTP_GET, []() {
    ShotRecipe r{93, 9, 8, 3, 0, 36, 4};
    r.replayOf = NOT_A_REPLAY;
    shotRec.start(r, nullptr, nullptr);
    for (uint32_t t = 0; t <= 30000; t += 250) {
      float w = t < 8000 ? 0 : min(36.0f, (t - 8000) / 1000.0f * 1.7f);
      float p = t < 8000 ? 3.0f : 9.0f;
      shotRec.sample(t, w, p, 93.0f + (t % 3000) / 3000.0f, t < 27000 ? 200 : 0,
                     t < 8000 ? 3.0f : 9.0f);
      if (t == 27000) shotRec.pumpStopped(t);
    }
    shotRec.finish(30000);
    shotRec.saveIfPending();
    server.send(200, "text/plain", "ok");
  });
#endif
  // The pages send the phone's clock so saved shots get a date (no RTC, no internet).
  server.on("/setTime", HTTP_GET, []() {
    uint32_t epoch = strtoul(server.arg("epoch").c_str(), nullptr, 10);
    if (epoch > 1700000000) ShotRecorder::setClock(epoch);
    server.send(200, "text/plain", ShotRecorder::clockValid() ? "1" : "0");
  });
  server.on("/logStatus", HTTP_GET, []() {
    dbgStatusOn = server.arg("on") == "1";
    Log.printf("[log] status line %s\n", dbgStatusOn ? "on" : "off");
    server.send(200, "text/plain", dbgStatusOn ? "1" : "0");
  });

  server.onNotFound(handleFileRequest);

}
