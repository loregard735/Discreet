#include <WiFi.h>
#include <WebServer.h>
#include <SD.h>
#include <SPI.h>
#include <dimmable_light.h>
#include <Wire.h>
#include <PID_v1.h>
#include <ArduinoOTA.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <NimBLEDevice.h>
// LOAD_CELL=1 builds the HX711 load cell under the drip tray as a fallback weight
// source when no Bluetooth scale is connected. Off by default: the Bluetooth scale
// is the only weight source and the HX711 library is not needed.
//   build with -DLOAD_CELL=1
#ifndef LOAD_CELL
#define LOAD_CELL 0
#endif
#if LOAD_CELL
#include <HX711.h>
#endif
#include "WebLog.h"
#include "LogPage.h"
#include "ShotLog.h"
#include "ProfileEngine.h"
#include "ProfileStore.h"
#include "MdnsAnnounce.h"

// ===== BLE Scale Variables (Timemore, see "BLE Scale" section) =====

NimBLEClient* scaleClient = nullptr;
NimBLERemoteCharacteristic* scaleWriteChar = nullptr;
NimBLEAdvertisedDevice* scaleTarget = nullptr;

volatile float scaleWeight = 0;
volatile bool scaleConnected = false;
volatile bool tareRequested = false;
volatile int  scaleBattery = -1;          // %, -1 = unknown
char scaleDeviceName[32] = "";            // "TIMEMORE_Dot"

// ===== Load cell (HX711), see LOAD_CELL =====
// The flags below exist in every build so the shot logic compiles unchanged;
// without LOAD_CELL loadCellValid stays false and weightSource is never 2.
#if LOAD_CELL
HX711 loadCell;
const float loadCellCalFactor = -642.9802;  // negative = your bench "-1 *" sign flip built in
#endif
volatile float loadCellWeight = 0;      // smoothed grams
volatile bool loadCellValid  = false;  // true only while samples are arriving
volatile bool loadCellTareRequested = false;
int weightSource = 0;   // 0 = none, 1 = BLE scale, 2 = load cell (locked at shot start)

#define RELAY_PIN 27
const bool RELAY_ON = LOW;                 // change to HIGH if your module is active-high
const unsigned long VALVE_DELAY_MS = 100;  // pump off -> valve fires
bool relayState = false;
unsigned long weightReachedTime = 0;

// ===== Scale zero check at shot start =====
const unsigned long SCALE_SETTLE_MS = 500;   // wait for the tare to take effect
const unsigned long SCALE_CHECK_MS  = 1000;  // must stay at zero for this long
const float         SCALE_ZERO_TOL  = 1.0;   // grams that count as "zero"
bool scaleChecked = false;                   // true = passed, weight cut-off allowed
bool scaleFailed  = false;                   // true = failed, scale ignored this shot

// Shot weight cutoff
double targetWeight = 36;     // g in the cup at the end of the shot
double weightOffset = 4;      // g of residual flow after the pump stops
bool weightReached = false;

// Wi-Fi Variables
String ssid;
String password;

WebServer server(80);

// SD card pins
#define SD_CS     32
#define SD_MOSI  25
#define SD_MISO  26
#define SD_SCK   33

//SSR Pins
#define SSR_PIN 13  

// Dimmer Pins
#define syncPin        19   //19  // Zero-cross sync input       new 19
#define thyristorPin   18   //18  // Thyristor (dimmer PWM output)
// The dimmer library needs -DNETWORK_FREQ_FIXED_60HZ -DFILTER_INT_PERIOD as compiler flags
// (a #define here does not reach its .cpp). tools/firmware/build.mjs adds them.
#if !defined(NETWORK_FREQ_FIXED_60HZ) && !defined(NETWORK_FREQ_FIXED_50HZ) && !defined(NETWORK_FREQ_RUNTIME)
#warning "Dimmer built for the library default, 50 Hz: build with tools/firmware/build.mjs (60 Hz)"
#endif
#ifndef FILTER_INT_PERIOD
#warning "Dimmer built without FILTER_INT_PERIOD: spurious zero-cross pulses will upset pump control"
#endif

// Thermocouple bit-bang SPI (MAX6675). Adafruit's max6675 lib returns one good
// sample then zeros on this board; a slow clock + SO pull-up + 220 ms conversion
// wait is reliable (see tools/sensor-test).
#define thermoCS  22
#define thermoCLK 23
#define thermoDO  21

//Pressure sensor pin
#define pressurepin 34

// Buzzer pin definition
#define BUZZER_PIN 4  // Change this to the actual GPIO you're using

// Load cell (HX711)
#define HX_DT   16
#define HX_SCK  17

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

// Blocking read: waits for the MAX6675 conversion window, then clocks 16 bits.
static double readThermoCelsius() {
  static unsigned long lastCsHigh = 0;
  unsigned long now = millis();
  unsigned long elapsed = lastCsHigh ? (now - lastCsHigh) : 0;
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

// PID Setup
double setpoint, input, output,setpointBoot;
double Kp = 48.0, Ki = 8, Kd = 50.0;

PID myPID(&input, &output, &setpoint, Kp, Ki, Kd, DIRECT);

//Pressure Variables
int pressuresetpoint = 9;
int PrePressureSetpoint = 3;
int PressureTarget = pressuresetpoint;
int pumppower = 0; 
int maxPressure = 12;
double currentPressure = 0;

// Timeing Intervals
const int PRESS_INTERVAL = 50;  // X ms
const int PID_INTERVAL = 300;  // >= MAX6675 conversion time (~220 ms)

// Timer Variables
unsigned long lastPIDTime = 0;
unsigned long DimlastUpdate = 0;
unsigned long LastPressCall = 0;
unsigned long lastPrintTime = 0;
unsigned long acDetectedTime = 0;
unsigned long elapsedTime = 0; // Shot time in milliseconds
int actime = 0;  // Shot time in seconds

//Steam Veriables
String brewTemp;
bool steaming = false;
double steamSetpoint;

//Other Variables
int offset = 9; // Due to probe location. If you ask for 100 you will get 91, tune this variable.
int preinftime = 8;

bool acDetected = false;
bool PIDonly = false;
bool shotStarted = false;
bool pumpPowerSetPreinf = false;
bool pumpPowerSetExtraction = false;

int bloomtime = 0;
int offcount = 0;

DimmableLight light(thyristorPin);

// ===== Shot profiles (ProfileEngine.h, ProfileStore.h) =====
// With a profile selected its phases replace pre-infusion / bloom / extraction; the
// weight cut-off (target - weightOffset) still ends the shot. Empty name = classic recipe.
prof::Profile activeProfile;
bool profileOn = false;
String profileWanted;          // from config.json, loaded once the SD card is up
prof::Runner profileRunner;
prof::PumpCtl profilePump;
prof::FlowMeter profileFlow;
unsigned long lastProfileTick = 0;

// ===== Manual ("analog") pressure: manual.html =====
// While on, the pressure of a shot is whatever the dial on manual.html says, moved
// live during the shot; it replaces the recipe and any profile. The weight cut-off
// still ends the shot. Not saved: every boot starts with it off.
bool manualOn = false;
float manualBar = 9;           // 0-9 bar; set from the recipe's pressure at boot
const float MANUAL_MAX_BAR = 9;

// ===== Serial diagnostics =====
// Everything goes through `Log` (WebLog.h): the UART as before, plus a RAM buffer
// shown at http://discreet.local/log, so the assembled machine can be debugged
// without a USB cable.
// Always on: a one-off warning when the thermocouple goes invalid (the heater is
// forced off and the UI only shows an odd temperature) and a [cfg] summary at boot.
// The [dbg] status line every DBG_INTERVAL ms can be switched on from the /log page;
// SERIAL_DEBUG starts with it on and adds the load cell trace.
//   build with -DSERIAL_DEBUG=1 (and optionally -DDBG_INTERVAL=250)
#ifndef SERIAL_DEBUG
#define SERIAL_DEBUG 0
#endif
#ifndef DBG_INTERVAL
#define DBG_INTERVAL 1000
#endif
WebLog Log;
ShotRecorder shotRec;       // extraction history, see ShotLog.h
uint32_t logBootId = 0;      // random per boot, lets the /log page notice a restart
bool dbgStatusOn = SERIAL_DEBUG;
bool probeFault = false;     // true while the thermocouple reading is rejected
bool configLoaded = false;   // config.json was read from the SD card
unsigned long lastDbgTime = 0;

//Functions
void handleApplyTheme() {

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

void handleFileRequest() {
  String path = server.uri();
  if (path.endsWith("/")) path += "index.html";

  String contentType = getContentType(path);

  File file = SD.open(path);
  if (!file || file.isDirectory()) {
    server.send(404, "text/plain", "File Not Found");
    return;
  }

  server.streamFile(file, contentType);
  file.close();
}

void handleListFiles() {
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

void handleDelete() {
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

void handleUpload() {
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

// Recipe changed from the web page: saved to config.json a few seconds after the
// last change (see saveRecipeIfChanged), so it is the default at the next boot.
bool recipeDirty = false;
unsigned long recipeChangedAt = 0;

void handleAdjust() {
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
  if (recipe) {
    recipeDirty = true;
    recipeChangedAt = millis();
  }

  if (var == "preinftime") {
    preinftime = constrain(nextInt(preinftime), 0, 20);
    pumppower = basePumpPowerForSetpoint(PrePressureSetpoint);
  }  
  else if (var == "bloomtime") {
    bloomtime = constrain(nextInt(bloomtime), 0, 20);
  }
  else if (var == "Pause") {
    light.setBrightness(0);
  }
  else if (var == "Resume") {
    light.setBrightness(pumppower);
  }
  else if (var == "setpoint") {
    setpoint = constrain(absSet ? (double)lroundf(fval) + offset : setpoint + val, 10 + offset, 96 + offset);
    setpointBoot = setpoint;
  }
  else if (var == "steam") {
    setpoint = steamSetpoint;
  }
    else if (var == "stopsteam") {
    setpoint = setpointBoot;
  }
  else if (var == "pressuresetpoint") {
    pressuresetpoint = constrain(nextInt(pressuresetpoint), 3, 13);
    pumppower = basePumpPowerForSetpoint(pressuresetpoint);
  }
  else if (var == "targetweight") {
    targetWeight = constrain(next(targetWeight), 0, 100);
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

// The recipe keys of config.json (setpoint is the brew one, even in steam mode).
void putRecipe(JsonDocument &doc) {
  doc["setpoint"]     = setpointBoot - offset;
  doc["targetWeight"] = targetWeight;
  doc["weightOffset"] = weightOffset;
  doc["pressure"]     = pressuresetpoint;
  doc["preinfusion"]  = preinftime;
  doc["prePressure"]  = PrePressureSetpoint;
  doc["bloom"]        = bloomtime;
  doc["profile"]      = profileOn ? activeProfile.name : "";
}

// Rewrites config.json with the current recipe, keeping everything else in it
// (Wi-Fi, PID, offsets). Written to a temporary file first, so a failed write
// cannot lose the Wi-Fi password. Never during a shot.
void saveRecipeIfChanged() {
  if (!recipeDirty || acDetected || millis() - recipeChangedAt < 3000) return;
  recipeDirty = false;

  StaticJsonDocument<1024> doc;
  File in = SD.open("/config.json", FILE_READ);
  if (!in) { Log.println("[cfg] recipe not saved: no config.json"); return; }
  DeserializationError err = deserializeJson(doc, in);
  in.close();
  if (err) { Log.printf("[cfg] recipe not saved: config.json unreadable (%s)\n", err.c_str()); return; }

  putRecipe(doc);
  File out = SD.open("/config.tmp", FILE_WRITE);
  if (!out) { Log.println("[cfg] recipe not saved: cannot write"); return; }
  bool ok = serializeJsonPretty(doc, out) > 0;
  out.close();
  if (!ok || !SD.remove("/config.json") || !SD.rename("/config.tmp", "/config.json")) {
    Log.println("[cfg] recipe not saved: write failed");
    return;
  }
  Log.printf("[cfg] recipe saved: %.0f C, %d bar, preinfusion %ds @ %d bar, bloom %ds, target %.1f g (-%.1f g), profile '%s'\n",
             setpointBoot - offset, pressuresetpoint, preinftime, PrePressureSetpoint, bloomtime,
             targetWeight, weightOffset, profileOn ? activeProfile.name : "");
}

void handleTemp() {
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

void handleGetValues() {
  
  StaticJsonDocument<768> doc;
  doc["setpoint"] = int(setpoint - offset);
  doc["preinftime"] = preinftime;
  doc["bloomtime"] = bloomtime;
  doc["pressure"] = currentPressure;
  doc["pumppower"] = pumppower;
  doc["pressuresetpoint"] = int(pressuresetpoint);
  doc["actime"] = actime;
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
  doc["profile"] = profileOn ? activeProfile.name : "";
  doc["manual"] = manualOn;
  doc["manualBar"] = manualBar;
  doc["shotMs"] = acDetected ? (millis() - acDetectedTime) : 0;
  doc["running"] = acDetected && !weightReached;
  doc["pressureTarget"] = acDetected && (manualOn || profileOn) ? profilePump.pressureTarget() : (float)PressureTarget;
  if (profileOn) {
    doc["profileTarget"] = shotTarget();
    doc["phases"] = activeProfile.nPhases;
    int ph = acDetected ? profileRunner.phase() : -1;
    doc["phase"] = ph;   // 0-based, -1 = no shot
    if (ph >= 0 && ph < activeProfile.nPhases) doc["phaseName"] = activeProfile.phases[ph].name;
  }

  // Use a buffer to generate the JSON, then send it
  String response;
  serializeJson(doc, response);
  server.send(200, "application/json", response);
}

void handlePressure() {
  server.send(200, "text/plain", String(currentPressure, 2));
}

// BUZZER_MUTE silences the buzzer for bench debugging: every beep is logged to
// serial instead. Build with -DBUZZER_MUTE=1.
#ifndef BUZZER_MUTE
#define BUZZER_MUTE 0
#endif

void beepBuzzer(int times, int beepDuration, int pauseDuration) {

  Log.printf("[beep] %d x %d ms%s\n", times, beepDuration, BUZZER_MUTE ? " (muted)" : "");
  if (BUZZER_MUTE) return;

  for (int i = 0; i < times; i++) {
    digitalWrite(BUZZER_PIN, HIGH);  // Turn buzzer on
    delay(beepDuration);
    digitalWrite(BUZZER_PIN, LOW);   // Turn buzzer off
    delay(pauseDuration);
  }
}

void getCurrentTheme() {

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

void runPID() {

  unsigned long PIDnow = millis();

  if ((PIDnow - lastPIDTime >= PID_INTERVAL)) { 
    lastPIDTime = PIDnow;

    input = readThermoCelsius();

    if (isnan(input) || input < 0 || input > 160) {
      digitalWrite(SSR_PIN, LOW); // SSR Off
      if (!probeFault) {  // once per fault, not 4x a second
        probeFault = true;
        Log.printf("[warn] thermocouple invalid (%s) -> heater forced off\n",
                      isnan(input) ? "no reading" : input < 0 ? "below 0 C" : "above 160 C");
      }
      return; // Exit function, SSR stays off
    }
    if (probeFault) {
      probeFault = false;
      Log.printf("[warn] thermocouple back: %.2f C\n", input);
    }

    myPID.Compute();

    digitalWrite(SSR_PIN, output >= 127 ? HIGH : LOW);
  }
}

void GetPressure(){

  if (!acDetected || relayState) { //Dont read pressure when not pulling a shot, or once the valve relay has fired. Pressure sensor is before the solenoid so will show boiler pressure.
    currentPressure = 0;
    return;
  }

  if (elapsedTime < 500) { //Dont read pressure for the first .5 seconds to let pressure build up escape
    currentPressure = 0;
    return;
  }

  unsigned long Pnow = millis();

  if (Pnow - LastPressCall >= PRESS_INTERVAL) {
    LastPressCall = Pnow; 
    int raw = analogRead(pressurepin);
    currentPressure = (raw * (maxPressure / 4095.0));
    currentPressure = round(currentPressure * 100) / 100.0;  // Limit to 2 decimals
  }

}

String getContentType(String filename) {
  if (filename.endsWith(".html")) return "text/html";
  if (filename.endsWith(".css"))  return "text/css";
  if (filename.endsWith(".js"))   return "application/javascript";
  if (filename.endsWith(".png"))  return "image/png";
  if (filename.endsWith(".jpg"))  return "image/jpeg";
  if (filename.endsWith(".ico"))  return "image/x-icon";
  if (filename.endsWith(".json")) return "application/json";
  return "text/plain";
}

int basePumpPowerForSetpoint(double Pumpsetpoint) {
  if (Pumpsetpoint <= 3) return 140;
  if (Pumpsetpoint <= 4) return 143;
  if (Pumpsetpoint <= 5) return 147;
  if (Pumpsetpoint <= 6) return 149;
  if (Pumpsetpoint <= 7) return 153;
  if (Pumpsetpoint <= 8) return 155;
  if (Pumpsetpoint <= 9) return 160;
  if (Pumpsetpoint <= 10) return 170;
  return 190;
}

void SetPump() {

  // Only update after boost every xxx ms
  if (millis() - DimlastUpdate > PRESS_INTERVAL) {
    DimlastUpdate = millis();

    static int callCount = 0;
    callCount++;
    // Slow - adjust pump power every 50ms (per count)
    if (callCount >= 4) {
      callCount = 0;
      if (currentPressure < PressureTarget - 0.2) { pumppower = constrain(pumppower + 1, 120, 255); }
      else if (currentPressure > PressureTarget + 0.2) { pumppower = constrain(pumppower - 2, 120, 255); }
    }

    // Fast - cut pump if overpressure every 50ms
    if (currentPressure > PressureTarget + 0.3) {light.setBrightness(0);}
    else {light.setBrightness(pumppower);}

  }

}

// /logData?from=N -> log text written since N. The headers carry what the page needs
// to ask for the next chunk and to notice a reboot or a buffer overrun.
void handleLogData() {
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

// ===== Shot profiles: web handlers =====
void sendCors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  // Chrome asks before a page from elsewhere talks to a private address
  server.sendHeader("Access-Control-Allow-Private-Network", "true");
}

void handleCorsPreflight() {
  sendCors();
  server.send(204);
}

// Selects a profile by name ("" = classic recipe). Returns "" or the error.
String selectProfile(const String &name) {
  if (!name.length()) {
    profileOn = false;
    Log.println("[profile] classic recipe");
    return "";
  }
  static prof::Profile p;
  String err = profstore::load(name.c_str(), p);
  if (err.length()) {
    Log.printf("[profile] '%s' not loaded: %s\n", name.c_str(), err.c_str());
    return err;
  }
  activeProfile = p;
  profileOn = true;
  Log.printf("[profile] '%s': %d phases, target %s\n", activeProfile.name, activeProfile.nPhases,
             isnan(activeProfile.targetWeight) ? "from the brew screen" : String(activeProfile.targetWeight, 1).c_str());
  return "";
}

// GET /profiles -> {"active":"Shot 1","names":["Shot 1",...],"error":""}
void handleProfiles() {
  sendCors();
  String names, err;
  int count = 0;
  if (SD.exists(profstore::PATH)) err = profstore::check(profstore::PATH, names, count);
  else names = "[]";
  StaticJsonDocument<512> d;
  d["active"] = profileOn ? activeProfile.name : "";
  d["error"] = err;
  String head;
  serializeJson(d, head);
  head.remove(head.length() - 1);   // drop the closing brace, add the raw names array
  server.send(200, "application/json", head + ",\"names\":" + (err.length() ? "[]" : names) + "}");
}

void handleProfilesFile() {
  sendCors();
  File f = SD.open(profstore::PATH, FILE_READ);
  if (!f) { server.send(200, "application/json", "{\"version\":1,\"profiles\":[]}"); return; }
  server.streamFile(f, "application/json");
  f.close();
}

// POST /saveProfiles, body = the whole profiles.json. Checked before it replaces the file.
void handleSaveProfiles() {
  sendCors();
  if (acDetected) { server.send(409, "text/plain", "A shot is running"); return; }
  const String &body = server.arg("plain");
  if (body.length() < 10 || body.length() > 60000) { server.send(400, "text/plain", "Empty or too large"); return; }
  File out = SD.open("/profiles.tmp", FILE_WRITE);
  if (!out) { server.send(500, "text/plain", "Cannot write the SD card"); return; }
  bool ok = out.print(body) == body.length();
  out.close();
  String names, err;
  int count = 0;
  if (ok) err = profstore::check("/profiles.tmp", names, count);
  if (!ok || err.length()) {
    SD.remove("/profiles.tmp");
    server.send(400, "text/plain", ok ? err : "Write failed");
    return;
  }
  SD.remove(profstore::PATH);
  if (!SD.rename("/profiles.tmp", profstore::PATH)) { server.send(500, "text/plain", "Rename failed"); return; }
  Log.printf("[profile] %d profiles saved\n", count);
  // Reload the selected one: its phases may have changed, or it may be gone
  if (profileOn) {
    String name = activeProfile.name;
    if (selectProfile(name).length()) { profileOn = false; recipeDirty = true; recipeChangedAt = millis(); }
  }
  server.send(200, "text/plain", String("Saved ") + count + " profiles");
}

// GET /selectProfile?name=... (empty = classic recipe)
void handleSelectProfile() {
  sendCors();
  if (acDetected) { server.send(409, "text/plain", "A shot is running"); return; }
  String err = selectProfile(server.arg("name"));
  if (err.length()) { server.send(400, "text/plain", err); return; }
  recipeDirty = true;            // remembered in config.json for the next boot
  recipeChangedAt = millis();
  server.send(200, "text/plain", "OK");
}

// GET /manual?on=1|0&bar=6.5 -> {"on":true,"bar":6.5}
// `bar` moves the dial at any time, during a shot too; `on` only between shots.
void handleManual() {
  sendCors();
  if (server.hasArg("on")) {
    bool on = server.arg("on") == "1";
    if (on != manualOn) {
      if (acDetected) { server.send(409, "text/plain", "A shot is running"); return; }
      manualOn = on;
      Log.printf("[manual] %s\n", on ? "on" : "off");
    }
  }
  if (server.hasArg("bar")) {
    float b = server.arg("bar").toFloat();
    if (!isnan(b)) manualBar = constrain(b, 0.0f, MANUAL_MAX_BAR);
  }
  char out[48];
  snprintf(out, sizeof(out), "{\"on\":%s,\"bar\":%.2f}", manualOn ? "true" : "false", manualBar);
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
    server.streamFile(file, "text/html");
    file.close();
  });

  server.on("/getConfig", HTTP_GET, []() {

    File file = SD.open("/config.json", FILE_READ);

    if (!file) {
      Log.println("Failed to open config.json");
      server.send(500, "text/plain", "Config not found");
      return;
    }

    server.streamFile(file, "application/json");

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
    float newTarget  = cfgValue(doc, "targetWeight",  0, 100,  36, targetWeight, fixed);
    float newWOffset = cfgValue(doc, "weightOffset",  0,  10,   1, weightOffset, fixed);
    float newSet     = cfgValue(doc, "setpoint",      0, 100,  90, setpoint - offset, fixed);
    float newSteam   = cfgValue(doc, "steamSetpoint", 120, 150, 135, steamSetpoint - offset, fixed);

    // The config page does not send the recipe from the brew screen: keep it
    if (!doc.containsKey("pressure"))    doc["pressure"]    = pressuresetpoint;
    if (!doc.containsKey("preinfusion")) doc["preinfusion"] = preinftime;
    if (!doc.containsKey("prePressure")) doc["prePressure"] = PrePressureSetpoint;
    if (!doc.containsKey("bloom"))       doc["bloom"]       = bloomtime;
    if (!doc.containsKey("profile"))     doc["profile"]     = profileOn ? activeProfile.name : "";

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
    setpoint      = newSet + offset;
    setpointBoot  = setpoint;   // otherwise leaving steam mode went back to the old one
    steamSetpoint = newSteam + offset;
    PIDonly       = doc["PIDonly"] | PIDonly;

    Log.println(fixed ? "Config saved (some values reset to defaults)" : "Config saved");

    server.send(200, "text/plain", fixed ? "Saved (some values reset to defaults)" : "Saved");

  });

  // Profiles. The editor is a page of its own (profile-editor/), not on the SD card,
  // so these answer cross-origin requests.
  server.on("/profiles", HTTP_GET, handleProfiles);
  server.on("/profiles.json", HTTP_GET, handleProfilesFile);
  server.on("/saveProfiles", HTTP_POST, handleSaveProfiles);
  server.on("/saveProfiles", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/selectProfile", HTTP_GET, handleSelectProfile);
  server.on("/manual", HTTP_GET, handleManual);

  server.on("/applyTheme", HTTP_GET, handleApplyTheme);
  server.on("/getCurrentTheme", HTTP_GET, getCurrentTheme);
  server.on("/adjust", handleAdjust);
  server.on("/temp", handleTemp);
  server.on("/getValues", handleGetValues);
  server.on("/pressure", handlePressure);
  server.on("/listFiles", HTTP_GET, handleListFiles);
  server.on("/delete", HTTP_GET, handleDelete);

  server.on("/log", HTTP_GET, []() {
    server.send_P(200, "text/html", LOG_PAGE);
  });
  server.on("/logData", HTTP_GET, handleLogData);
#if SHOT_TEST
  // Bench only (-DSHOT_TEST=1): a synthetic 30 s shot through the real recorder.
  server.on("/shotTest", HTTP_GET, []() {
    shotRec.start({93, 9, 8, 3, 0, 36, 4});
    for (uint32_t t = 0; t <= 30000; t += 250) {
      float w = t < 8000 ? 0 : min(36.0f, (t - 8000) / 1000.0f * 1.7f);
      float p = t < 8000 ? 3.0f : 9.0f;
      shotRec.sample(t, w, p, 93.0f + (t % 3000) / 3000.0f, t < 27000 ? 200 : 0);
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

void startSD(){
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
    targetWeight = doc["targetWeight"] | targetWeight; 
    weightOffset = doc["weightOffset"] | weightOffset; 
    steamSetpoint = doc["steamSetpoint"] | steamSetpoint;
    PIDonly = doc["PIDonly"] | PIDonly;
    // Recipe saved from the brew screen (saveRecipeIfChanged)
    pressuresetpoint    = constrain((int)(doc["pressure"]    | pressuresetpoint), 3, 13);
    preinftime          = constrain((int)(doc["preinfusion"] | preinftime), 0, 20);
    PrePressureSetpoint = constrain((int)(doc["prePressure"] | PrePressureSetpoint), 1, 9);
    bloomtime           = constrain((int)(doc["bloom"]       | bloomtime), 0, 20);
    profileWanted       = (const char *)(doc["profile"] | "");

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

void startWiFi(){

  WiFi.setHostname("discreet");   // name in the router's device list; must come before mode()
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());

  unsigned long t0 = millis();
  Log.println("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
   delay(500);
   Log.print(".");
  }

  if (WiFi.status() != WL_CONNECTED) {
    beepBuzzer(5,1000,200);
    Log.println("FAILED connecting to WiFi");
  } else {
    beepBuzzer(1,500,100);
    Log.println("WiFi Connected!");
    wifiOnConnected();
  }

}

bool wifiUp = false;
const unsigned long MDNS_ANNOUNCE_MS = MDNS_TTL_S * 1000UL / 4;

void startMDNS() {
  if (MDNS.begin("discreet")) {
    MDNS.addService("http", "tcp", 80);
    Log.println("mDNS started - access at http://discreet.local");
  } else {
    Log.println("mDNS FAILED to start");
  }
}

void wifiOnConnected() {
  wifiUp = true;
  // Keep DHCP running: WiFi.config() with this same address releases the lease, and the
  // router then gives the board's IP to another device.
  Log.println("IP:  " + WiFi.localIP().toString());
  Log.println("GW:  " + WiFi.gatewayIP().toString());
  Log.println("DNS: " + WiFi.dnsIP().toString());
}

// startWiFi() tries once, at boot. If that fails (router slow to come up after a
// power cut) or the link drops later, keep retrying from loop() without blocking it.
void wifiKeepAlive() {
  static unsigned long lastTry = 0;
  static unsigned long lastAnnounce = 0;
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiUp) {
      Log.println("WiFi reconnected");
      wifiOnConnected();
      // After a reconnect the mDNS responder still answers direct queries but no
      // longer the multicast ones, so discreet.local stops resolving: restart it.
      MDNS.end();
      startMDNS();
    }
    if (millis() - lastAnnounce >= MDNS_ANNOUNCE_MS) {
      lastAnnounce = millis();
      mdnsAnnounce();
    }
    return;
  }
  if (wifiUp) {
    wifiUp = false;
    lastTry = millis();   // give the core's own auto-reconnect a first go
    Log.println("WiFi lost");
  }
  if (millis() - lastTry < 15000) return;
  lastTry = millis();
  Log.println("WiFi: retrying");
  WiFi.disconnect();
  WiFi.begin(ssid.c_str(), password.c_str());
}

void steam(){

  if (input > steamSetpoint - 5 && !steaming){
    beepBuzzer(3,100,100);
    steaming = true;
  }
  if (input < steamSetpoint - 20 && steaming){steaming = false;}
  
}


/*
Bluetooth Scale Intigration Code START
*/
// ===== BLE Scale (Timemore "2025" protocol: Echo Dot / DOT, Basic 3, Espresso) =====
// Port of the protocol in github.com/loregard735/brewscale (docs/BLE_PROTOCOL.md),
// confirmed there on a TIMEMORE_Dot (TES017, fw v1.0.4).
//
// Frame (both directions): A5 5A | type | cmd | len (u16 BE) | payload | CRC16 (u16 BE)
//   type 0x02 = read (no payload), 0x03 = write; from the scale 0x01 = spontaneous
//   (weight ~10 Hz, battery), 0x02 = read reply, 0x03 = write ack (payload[0] == 1 → ok).
//   CRC-16/MODBUS over header + payload, stored big-endian. The DOT sends 00 00 there,
//   so incoming CRCs are not checked; outgoing frames always carry the real CRC.
//
// Connection: find the scale by manufacturer data (company 0xFFFF, byte 0 = 1
// "connectable", byte 1 = model code) → connect (MTU exchange) → subscribe FFF1 →
// wait 500 ms → read battery, model, unit, name → ready once the model (0x13) answers.

static const uint8_t SC_CMD_WEIGHT = 0x01;
static const uint8_t SC_CMD_BATTERY = 0x05;
static const uint8_t SC_CMD_UNIT = 0x06;
static const uint8_t SC_CMD_NAME = 0x0C;
static const uint8_t SC_CMD_TARE = 0x0D;
static const uint8_t SC_CMD_FIRMWARE = 0x10;
static const uint8_t SC_CMD_MODEL = 0x13;

static const unsigned long SCALE_MODEL_TIMEOUT_MS = 3000;   // per try, two tries
static const unsigned long SCALE_WRITE_GAP_MS = 100;        // the scale dislikes write bursts
static const unsigned long SCALE_RETRY_DELAY_MS = 2000;     // after a drop or failed attempt

volatile int  scaleUnitCode = 0;          // 0x06 reply: 1 → ÷100, anything else → ÷10
volatile bool scaleModelOk = false;       // set by the 0x13 reply; required for "connected"
char scaleModelName[16] = "";             // "TES017" = DOT

static uint16_t scaleCrc16(const uint8_t* d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

// Builds a frame into `out` (needs len + 8 bytes); returns its size.
static size_t scaleFrame(uint8_t* out, uint8_t type, uint8_t cmd, const uint8_t* payload, uint16_t len) {
  out[0] = 0xA5; out[1] = 0x5A; out[2] = type; out[3] = cmd;
  out[4] = len >> 8; out[5] = len & 0xFF;
  if (len) memcpy(out + 6, payload, len);
  uint16_t crc = scaleCrc16(out, 6 + len);
  out[6 + len] = crc >> 8; out[7 + len] = crc & 0xFF;
  return len + 8;
}

static bool scaleSend(const uint8_t* frame, size_t n) {
  if (!scaleWriteChar) return false;
  bool ok = scaleWriteChar->writeValue(frame, n, scaleWriteChar->canWrite());
  vTaskDelay(pdMS_TO_TICKS(SCALE_WRITE_GAP_MS));
  return ok;
}

static bool scaleRead(uint8_t cmd) {
  uint8_t f[8];
  return scaleSend(f, scaleFrame(f, 0x02, cmd, nullptr, 0));
}

static bool scaleTare() {
  const uint8_t p[2] = {0, 0};
  uint8_t f[10];
  return scaleSend(f, scaleFrame(f, 0x03, SC_CMD_TARE, p, 2));   // A5 5A 03 0D 00 02 00 00 7B FC
}

static void scaleCopyText(char* dst, size_t cap, const uint8_t* p, size_t n) {
  size_t k = 0;
  for (size_t i = 0; i < n && k + 1 < cap; i++) if (p[i] > ' ' && p[i] < 0x7F) dst[k++] = p[i];
  dst[k] = '\0';
}

// Runs on the NimBLE host task (notify callback).
static void scaleHandleFrame(uint8_t type, uint8_t cmd, const uint8_t* p, uint16_t n) {
  if (type == 0x03) {   // write ack
    Log.printf("Scale: ack cmd 0x%02X %s\n", cmd, (n && p[0] == 1) ? "ok" : "FAILED");
    return;
  }
  switch (cmd) {
    case SC_CMD_WEIGHT:
      if (n >= 8) {   // i32 BE weight, i16 BE flow, u16 BE timer, [u8 overload]
        int32_t raw = (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]);
        scaleWeight = raw / (scaleUnitCode == 1 ? 100.0f : 10.0f);
      }
      break;
    case SC_CMD_BATTERY:
      if (n >= 2) scaleBattery = p[1];
      break;
    case SC_CMD_UNIT:
      if (n >= 1) scaleUnitCode = p[0];
      break;
    case SC_CMD_NAME:
      scaleCopyText(scaleDeviceName, sizeof(scaleDeviceName), p, n);
      break;
    case SC_CMD_FIRMWARE: {
      char fw[16];
      scaleCopyText(fw, sizeof(fw), p, n);
      Log.printf("Scale: firmware %s\n", fw);
      break;
    }
    case SC_CMD_MODEL:
      scaleCopyText(scaleModelName, sizeof(scaleModelName), p, n);
      // TES08 is the legacy protocol, not supported
      scaleModelOk = scaleModelName[0] && strncmp(scaleModelName, "TES08", 5) != 0;
      break;
  }
}

// A notification may hold several frames, or part of one; keep the remainder.
static uint8_t scaleRx[512];
static size_t scaleRxLen = 0;

void scaleNotify(NimBLERemoteCharacteristic* c, uint8_t* d, size_t len, bool isNotify) {
  if (scaleRxLen + len > sizeof(scaleRx)) scaleRxLen = 0;   // garbage, start over
  memcpy(scaleRx + scaleRxLen, d, len);
  scaleRxLen += len;

  size_t i = 0;
  while (true) {
    size_t s = i;
    while (s + 1 < scaleRxLen && !(scaleRx[s] == 0xA5 && scaleRx[s + 1] == 0x5A)) s++;
    if (s + 1 >= scaleRxLen) {   // no header: keep a trailing A5, it may start the next frame
      i = (scaleRxLen && scaleRx[scaleRxLen - 1] == 0xA5) ? scaleRxLen - 1 : scaleRxLen;
      break;
    }
    if (scaleRxLen - s < 6) { i = s; break; }
    uint16_t plen = ((uint16_t)scaleRx[s + 4] << 8) | scaleRx[s + 5];
    if (plen + 8 > sizeof(scaleRx)) { i = s + 2; continue; }
    if (scaleRxLen - s < (size_t)plen + 8) { i = s; break; }
    scaleHandleFrame(scaleRx[s + 2], scaleRx[s + 3], scaleRx + s + 6, plen);
    i = s + plen + 8;
  }
  if (i >= scaleRxLen) scaleRxLen = 0;
  else { memmove(scaleRx, scaleRx + i, scaleRxLen - i); scaleRxLen -= i; }
}

class ScaleScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    if (scaleTarget || scaleConnected) return;
    if (!dev->isConnectable()) return;
    // A scale already bonded to this ESP32 may advertise without the Timemore data
    // (directed advertising to its bonded central), so its address alone is enough.
    bool match = NimBLEDevice::isBonded(dev->getAddress());
    for (uint8_t k = 0; !match && k < dev->getManufacturerDataCount(); k++) {
      std::string m = dev->getManufacturerData(k);   // company ID (LE) + data
      if (m.size() < 4 || (uint8_t)m[0] != 0xFF || (uint8_t)m[1] != 0xFF) continue;
      uint8_t kind = m[2], model = m[3];
      // kind 2 "global": not paired with anyone, any central may connect (the
      //   brewscale app connects on it from its list);
      // kind 1 "connectable": paired, looking for its central.
      // While a scale is paired with a phone it stays silent to everyone else
      // (bench, 2026-12-13): unpair it from the phone first.
      match = (kind == 1 || kind == 2) && model >= 1 && model <= 3;   // 1 DOT, 2 Basic 3, 3 Espresso
    }
    if (!match) return;
    NimBLEDevice::getScan()->stop();
    scaleTarget = new NimBLEAdvertisedDevice(*dev);
  }
};

bool connectScale(NimBLEAdvertisedDevice* dev) {
  Log.printf("Scale: connecting to %s (%s)\n", dev->getAddress().toString().c_str(),
             dev->haveName() ? dev->getName().c_str() : "no name");
  scaleClient = NimBLEDevice::createClient();
  if (!scaleClient->connect(dev)) {
    Log.printf("Scale: connect failed (error %d)\n", scaleClient->getLastError());
    return false;
  }   // also exchanges MTU
  NimBLERemoteService* svc = scaleClient->getService("FFF0");
  if (!svc) { Log.println("Scale: service FFF0 not found"); return false; }
  NimBLERemoteCharacteristic* notifyChar = svc->getCharacteristic("FFF1");
  scaleWriteChar = svc->getCharacteristic("FFF2");
  if (!notifyChar || !notifyChar->canNotify() || !scaleWriteChar) { Log.println("Scale: FFF1/FFF2 missing"); return false; }

  scaleRxLen = 0;
  scaleModelOk = false;
  scaleUnitCode = 0;
  scaleBattery = -1;
  scaleModelName[0] = scaleDeviceName[0] = '\0';
  // If the scale asks for pairing, NimBLE bonds (Just Works) and retries the CCCD write.
  if (!notifyChar->subscribe(true, scaleNotify)) { Log.println("Scale: subscribe failed"); return false; }

  vTaskDelay(pdMS_TO_TICKS(500));   // as the original app: 500 ms after notify is on
  for (int attempt = 0; attempt < 2 && !scaleModelOk; attempt++) {
    if (attempt == 0) {
      scaleRead(SC_CMD_BATTERY);
      scaleRead(SC_CMD_MODEL);
      scaleRead(SC_CMD_UNIT);       // weight divisor
      scaleRead(SC_CMD_NAME);
      scaleRead(SC_CMD_FIRMWARE);
    } else {
      scaleRead(SC_CMD_MODEL);
    }
    unsigned long t0 = millis();
    while (!scaleModelOk && millis() - t0 < SCALE_MODEL_TIMEOUT_MS && scaleClient->isConnected())
      vTaskDelay(pdMS_TO_TICKS(50));
  }
  if (!scaleModelOk) {
    Log.printf("Scale: no valid model reply (got '%s')\n", scaleModelName);
    return false;
  }
  Log.printf("Scale: ready, %s, battery %d%%, MTU %u, %s\n", scaleModelName, (int)scaleBattery,
             scaleClient->getMTU(), NimBLEDevice::isBonded(dev->getAddress()) ? "bonded" : "not bonded");
  return true;
}

void scaleCleanup() {
  if (scaleClient) { NimBLEDevice::deleteClient(scaleClient); scaleClient = nullptr; }
  scaleWriteChar = nullptr;
  scaleConnected = false;
  scaleModelOk = false;
  scaleWeight = 0;
}

void scaleTask(void* param) {
  for (;;) {
    if (scaleTarget) {
      NimBLEAdvertisedDevice* dev = scaleTarget;
      if (connectScale(dev)) {
        scaleConnected = true;
      } else {
        scaleCleanup();
        vTaskDelay(pdMS_TO_TICKS(SCALE_RETRY_DELAY_MS));
      }
      delete dev;
      scaleTarget = nullptr;
    }
    else if (!scaleConnected && !NimBLEDevice::getScan()->isScanning()) {
      if (!NimBLEDevice::getScan()->start(0, false)) Log.println("Scale: scan start FAILED");
    }

    if (scaleConnected && (!scaleClient || !scaleClient->isConnected())) {
      Log.println("Scale: disconnected, searching again");
      scaleCleanup();
      vTaskDelay(pdMS_TO_TICKS(SCALE_RETRY_DELAY_MS));
    }

    if (tareRequested) {
      tareRequested = false;
      if (scaleConnected && !scaleTare()) Log.println("Scale: tare write failed");
    }
    vTaskDelay(pdMS_TO_TICKS(50));   // short, so the shot-start tare goes out quickly
  }
}
/*
Bluetooth Scale Intigration Code END
*/

#if LOAD_CELL
// ===== Load cell task =====
void loadCellTask(void* param) {
  const float ALPHA = 0.2f;
  bool first = true;
  float smoothed = 0;
  float tareOffset = 0;
  unsigned long lastSample = 0, lastDebug = 0;

  for (;;) {
    if (loadCell.is_ready()) {
      if (first) {
        loadCell.tare(10);          // blocks this task only (~1 s), not the main loop
        first = false;
        smoothed = 0;
      } else {
        float raw = loadCell.get_units(1);
        smoothed = ALPHA * raw + (1.0f - ALPHA) * smoothed;
        if (loadCellTareRequested) {
          tareOffset = smoothed;
          loadCellTareRequested = false;
        }
        loadCellWeight = smoothed - tareOffset;
        lastSample = millis();
      }
    }

    loadCellValid = !first && (millis() - lastSample < 1000);

#if SERIAL_DEBUG
    if (millis() - lastDebug >= 500) {
      lastDebug = millis();
      Log.printf("LoadCell: %.1f g  valid=%d\n", loadCellWeight, loadCellValid);
    }
#endif

    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
#endif  // LOAD_CELL

// Returns the posted value for `key` if it is a number within lo..hi.
// A missing key keeps the current value; anything out of range becomes `def`.
// The clean value is written back into the document so the saved file holds it too.
static float cfgValue(JsonDocument &doc, const char *key, float lo, float hi,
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

// What the firmware is actually running with, read back from the live objects
// rather than from config.json.
void printConfig() {
  Log.printf("[cfg] config.json %s\n", configLoaded ? "loaded" : "NOT loaded, using built-in defaults");
  Log.printf("[cfg] brew %.1f C (setpoint %.1f, offset %d) | steam %.1f C | PIDonly=%d\n",
                setpoint - offset, setpoint, offset, steamSetpoint - offset, PIDonly);
  Log.printf("[cfg] PID in use %.1f/%.1f/%.1f | in config %.1f/%.1f/%.1f\n",
                myPID.GetKp(), myPID.GetKi(), myPID.GetKd(), Kp, Ki, Kd);
  if (myPID.GetKp() != Kp || myPID.GetKi() != Ki || myPID.GetKd() != Kd) {
    Log.println("[cfg] PID rejected the config.json tunings (negative value?), keeping the ones in use");
  }
  Log.printf("[cfg] shot: preinfusion %ds @ %d bar, bloom %ds, extraction %d bar, target %.0f g (-%.0f g)\n",
                preinftime, PrePressureSetpoint, bloomtime, pressuresetpoint, targetWeight, weightOffset);
  if (profileOn) Log.printf("[cfg] profile '%s' (%d phases) replaces the recipe above\n", activeProfile.name, activeProfile.nPhases);
}

void debugStatus() {
  if (!dbgStatusOn) return;
  unsigned long now = millis();
  if (now - lastDbgTime < DBG_INTERVAL) return;
  lastDbgTime = now;
  Log.printf("[dbg] T %.1f/%.1f C out %.0f%s | P %.2f/%.1f bar pump %d | shot %d %.1fs | w %.1f g src %d",
                input, setpoint, output, probeFault ? " PROBE FAULT" : "",
                currentPressure, (profileOn || manualOn) ? profilePump.pressureTarget() : (float)PressureTarget, pumppower,
                acDetected, elapsedTime / 1000.0,
                weightSource == 2 ? loadCellWeight : scaleWeight, weightSource);
  if (profileOn && !manualOn && acDetected) Log.printf(" | phase %d flow %.2f", profileRunner.phase() + 1, profileFlow.value());
  Log.printf(" | heap %u\n", ESP.getFreeHeap());
}

static const char *resetReasonText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "power on / EN button";
    case ESP_RST_EXT:      return "reset pin";
    case ESP_RST_SW:       return "software (OTA / restart)";
    case ESP_RST_PANIC:    return "PANIC (crash)";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_DEEPSLEEP:return "deep sleep";
    case ESP_RST_BROWNOUT: return "BROWNOUT (supply dipped)";
    case ESP_RST_SDIO:     return "SDIO";
    default:               return "unknown";
  }
}

// ===== Shot profiles: running one =====
// Pump stop at the end of a shot (weight reached, or the profile's last phase):
// the valve fires VALVE_DELAY_MS later, from loop().
void stopPump() {
  weightReached = true;
  weightReachedTime = millis();
  shotRec.pumpStopped(weightReachedTime - acDetectedTime);
  pumppower = 0;
  light.setBrightness(pumppower);
}

// The target weight of this shot: the profile's, or the brew screen's.
double shotTarget() {
  return profileOn && !manualOn && !isnan(activeProfile.targetWeight) ? activeProfile.targetWeight : targetWeight;
}

// What the profile sees. Weight (and so flow) only once the scale passed its zero check.
prof::Sensors profileSensors() {
  float w = NAN;
  if (scaleChecked) {
    if (weightSource == 1 && scaleConnected) w = scaleWeight;
    else if (weightSource == 2 && loadCellValid) w = loadCellWeight;
  }
  unsigned long now = millis();
  prof::Sensors s;
  s.shotMs = now - acDetectedTime;
  s.pressure = currentPressure;
  s.weight = w;
  s.flow = profileFlow.update(now, w);
  s.temp = probeFault ? NAN : (float)(input - offset);
  s.powerPct = prof::PumpCtl::dimmerToPower(pumppower);
  return s;
}

void logPhase(uint32_t shotMs) {
  int i = profileRunner.phase();
  Log.printf("[profile] %.1f s: phase %d/%d '%s'\n", shotMs / 1000.0, i + 1, activeProfile.nPhases,
             activeProfile.phases[i].name);
  shotRec.phaseMark(shotMs, i);
}

void startProfileShot() {
  profilePump.reset();
  profileFlow.reset();
  lastProfileTick = 0;
  prof::Sensors s = profileSensors();
  profileRunner.start(&activeProfile, shotTarget(), s);
  logPhase(s.shotMs);
}

// Every PumpCtl::PERIOD_MS during a profile shot, until the pump stops.
void runProfile() {
  unsigned long now = millis();
  if (now - lastProfileTick < prof::PumpCtl::PERIOD_MS) return;
  lastProfileTick = now;
  prof::Sensors s = profileSensors();
  prof::Command c = profileRunner.update(s);
  if (profileRunner.ended()) {
    Log.printf("[profile] %.1f s: last phase done, pump off\n", s.shotMs / 1000.0);
    stopPump();
    return;
  }
  if (c.phaseChanged) logPhase(s.shotMs);
  pumppower = profilePump.update(c, s);
  light.setBrightness(pumppower);
}

// Manual pressure: the same pressure loop as a profile phase, its target the dial.
void startManualShot() {
  profilePump.reset();
  profileFlow.reset();
  lastProfileTick = 0;
  Log.printf("[manual] shot starts at %.1f bar\n", manualBar);
}

void runManual() {
  unsigned long now = millis();
  if (now - lastProfileTick < prof::PumpCtl::PERIOD_MS) return;
  lastProfileTick = now;
  prof::Sensors s = profileSensors();
  prof::Command c{prof::CTRL_PRESSURE, manualBar, NAN, 0, false};
  pumppower = profilePump.update(c, s);
  light.setBrightness(pumppower);
}

void setup() {
  digitalWrite(RELAY_PIN, !RELAY_ON);
  pinMode(RELAY_PIN, OUTPUT);

  Serial.begin(115200);
  delay(2000);
  logBootId = esp_random();
  Log.printf("--- boot, reset reason: %s ---\n", resetReasonText(esp_reset_reason()));

  pinMode(BUZZER_PIN, OUTPUT);
  
  //load config.json
  loadSDConfig();
  //start WiFi
  startWiFi();

  // Start SD card again after Wifi (having SD running and starting wifi breaks the SD card)
  startSD();
  if (profileWanted.length()) selectProfile(profileWanted);
  manualBar = constrain((float)pressuresetpoint, 0.0f, MANUAL_MAX_BAR);
 
  // OTA Setup
  ArduinoOTA.setHostname("Discreet"); // Set a unique hostname
  ArduinoOTA.setPassword("discreet"); // Optional: Set a password for security
  // loop() is blocked while the image arrives, so runPID() cannot switch the SSR off.
  ArduinoOTA.onStart([]() {
    digitalWrite(SSR_PIN, LOW);
    Log.println("[ota] update started, heater off");
  });
  ArduinoOTA.begin(); // Start OTA service

  // === Web Routes ===
  setupServerRoutes();

  // === Start Server ===
  server.begin();
  Log.println("HTTP server started.");

    //Dimmer Setup
  pinMode(SSR_PIN, OUTPUT);
  // Pull-up must be set through the dimmer library: DimmableLight::begin() re-applies
  // pinMode(syncPin, …) and would wipe a plain INPUT_PULLUP. Without it, an unplugged
  // Z-C pin floats, reads LOW, and starts a phantom shot that also kills temp reads.
  DimmableLight::setSyncPin(syncPin);
  DimmableLight::setSyncPullup(true);
  DimmableLight::begin();

  // Thermocouple pins before the first PID read
  thermoPinsInit();

  // PID setup
  myPID.SetTunings(Kp, Ki, Kd); // the PID object was built with the compiled-in defaults, before config.json was read
  myPID.SetSampleTime(PID_INTERVAL);
  myPID.SetOutputLimits(0, 255);
  myPID.SetMode(AUTOMATIC);
  
  startMDNS();
  
  // BLE scale START
  NimBLEDevice::init("");
  NimBLEDevice::setMTU(247);                      // as the brewscale app
  NimBLEDevice::setSecurityAuth(true, false, true); // bond, Just Works, if the scale asks
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(new ScaleScanCallbacks());
  scan->setInterval(100);   // window == interval: listen all the time (Wi-Fi still
  scan->setWindow(100);     // gets its share through coexistence), like a phone does
  scan->setActiveScan(true);
  // The ESP32 boots 10-40 min before the scale is switched on, so it scans the whole time.
  // Duplicate filter off: otherwise each address is reported once per scan, and an
  // advert seen while busy (or the scale's "global" advert before the connectable
  // one) would hide every later one. Max results 0: report, don't keep a list that
  // would grow for hours with phones' random addresses.
  scan->setDuplicateFilter(0);
  scan->setMaxResults(0);
  xTaskCreate(scaleTask, "scale", 6144, NULL, 1, NULL);
  // BLE scale END

#if LOAD_CELL
  loadCell.begin(HX_DT, HX_SCK);
  loadCell.set_scale(loadCellCalFactor);
  xTaskCreatePinnedToCore(loadCellTask, "loadcell", 4096, NULL, 1, NULL, 0);
#endif

  printConfig();

  delay(2000); //delay before anything starts happening.
  //setpoint = 10; // OVERIDE FOR DEVELOPMENT

}

void loop() {

  wifiKeepAlive();
  if (!acDetected) shotRec.saveIfPending();   // SD write after the shot, never during it
  saveRecipeIfChanged();
  ArduinoOTA.handle(); // Handle OTA updates
  server.handleClient();
  GetPressure();
  runPID();
  steam();
  debugStatus();

  // AC detection
  if (digitalRead(syncPin) == LOW && !acDetected && !PIDonly) {
    acDetectedTime = millis();
    acDetected = true;
  }


  if (acDetected) {

    // Run once at shot start
    if (!shotStarted) {
      shotStarted = true;
      tareRequested = true;
      loadCellTareRequested = true;
      preinftime = (bloomtime > 0 && preinftime < 5) ? 8 : preinftime;
      weightSource = scaleConnected ? 1 : (loadCellValid ? 2 : 0);   // <-- add
      scaleChecked = false;
      scaleFailed  = false;
      ShotRecipe r{(float)(setpoint - offset), pressuresetpoint, preinftime, PrePressureSetpoint,
                   bloomtime, (float)shotTarget(), (float)weightOffset};
      if (manualOn) strlcpy(r.profile, "Manual", sizeof(r.profile));
      else if (profileOn) strlcpy(r.profile, activeProfile.name, sizeof(r.profile));
      shotRec.start(r);
      if (manualOn) startManualShot();
      else if (profileOn) startProfileShot();
    }

    // Extraction history: until the lever is switched off, drips after the pump included
    {
      float w = weightSource == 1 ? (scaleConnected ? (float)scaleWeight : NAN)
              : weightSource == 2 ? (loadCellValid ? (float)loadCellWeight : NAN) : NAN;
      shotRec.sample(millis() - acDetectedTime, w, currentPressure,
                     probeFault ? NAN : (float)(input - offset), pumppower);
    }

    
    if (!weightReached) { //only run shot lodgic when weight is not reached.
      
      // Calculate shot time
      elapsedTime = millis() - acDetectedTime;
      actime = elapsedTime / 1000;

      // ---- Scale zero check ----
      if (weightSource != 0 && !scaleChecked && !scaleFailed) {
        float w = (weightSource == 1) ? scaleWeight : loadCellWeight;
        if (weightSource == 1 && !scaleConnected) {
          scaleFailed = true;
        } else if (weightSource == 2 && !loadCellValid) {
          scaleFailed = true;
        } else if (elapsedTime >= SCALE_SETTLE_MS) {
          if (fabsf(w) > SCALE_ZERO_TOL) {
            scaleFailed = true;
            Log.printf("Scale zero check FAILED: %.1f g at %lu ms\n", w, elapsedTime);
          } else if (elapsedTime >= SCALE_SETTLE_MS + SCALE_CHECK_MS) {
            scaleChecked = true;
            Log.println("Scale zero check passed");
          }
        }
      }

      // --- MANUAL: the dial on manual.html sets the pressure ---
      if (manualOn) {
        runManual();
      }

      // --- PROFILE: its phases instead of the classic recipe ---
      else if (profileOn) {
        runProfile();
      }

      // --- PRE-INFUSION ---
      else if (preinftime > 0 && actime < preinftime) {
      if (currentPressure <= PrePressureSetpoint - 1) {
        pumppower = 255;
        light.setBrightness(pumppower); 
        pumpPowerSetPreinf = false;     
      }
      else if (!pumpPowerSetPreinf) {
         PressureTarget = PrePressureSetpoint;
         pumppower = basePumpPowerForSetpoint(PressureTarget);
         light.setBrightness(pumppower);
         pumpPowerSetPreinf = true;  // prevents running again
         SetPump();
      }
      else SetPump();
      }

      // --- BLOOM ---
      else if (bloomtime > 0 && actime < preinftime + bloomtime) {
      pumppower = 0;
      light.setBrightness(pumppower);
      }

      // --- EXTRACTION ---
      else {
      if (currentPressure < pressuresetpoint - 2) {
        pumppower = 255;
        light.setBrightness(pumppower);
        pumpPowerSetExtraction = false;
      }
      else if (!pumpPowerSetExtraction) {
         PressureTarget = pressuresetpoint;
         pumppower = basePumpPowerForSetpoint(PressureTarget); // runs once
         light.setBrightness(pumppower);
         pumpPowerSetExtraction = true;  // prevents it running again
         SetPump();
      }
      else SetPump();
      }
    
      float activeWeight = (weightSource == 1) ? scaleWeight : loadCellWeight;
      if (!weightReached && scaleChecked && (weightSource == 1 || (weightSource == 2 && loadCellValid)) &&
          elapsedTime > 1500 && activeWeight >= shotTarget() - weightOffset) {
        stopPump();
      }
    
    }
    
    // Fire the valve a short time after the pump stops
    if (weightReached && !relayState && millis() - weightReachedTime >= VALVE_DELAY_MS) {
      relayState = true;
      digitalWrite(RELAY_PIN, RELAY_ON);
    }

    // AC Turned off
    if (digitalRead(syncPin) == HIGH) offcount++;
    else offcount = 0;

    if (offcount >= 100) {
      shotRec.finish(millis() - acDetectedTime);
      acDetected = false;
      shotStarted = false;
      pumpPowerSetPreinf = false;
      pumpPowerSetExtraction = false;
      offcount = 0;
      weightReached = false;
      relayState = false;                    // <-- add
      digitalWrite(RELAY_PIN, !RELAY_ON);    // <-- add
    }
  }
}