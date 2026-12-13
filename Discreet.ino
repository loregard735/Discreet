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
#include <HX711.h>
#include "WebLog.h"
#include "LogPage.h"

// ===== BLE Scale Variables (KP2048B) =====
static NimBLEUUID SCALE_SERVICE_UUID("0000FFB0-0000-1000-8000-00805F9B34FB");
static NimBLEUUID SCALE_DATA_UUID("0000FFB2-0000-1000-8000-00805F9B34FB");
static NimBLEUUID SCALE_WRITE_UUID("0000FFB1-0000-1000-8000-00805F9B34FB");


NimBLEClient* scaleClient = nullptr;
NimBLERemoteCharacteristic* scaleWriteChar = nullptr;
NimBLEAdvertisedDevice* scaleTarget = nullptr;

volatile float scaleWeight = 0;
volatile bool scaleConnected = false;
volatile bool tareRequested = false;

// ===== Load cell (HX711) =====
HX711 loadCell;
volatile float loadCellWeight = 0;      // smoothed grams
volatile bool loadCellValid  = false;  // true only while samples are arriving
volatile bool loadCellTareRequested = false;
int weightSource = 0;   // 0 = none, 1 = BLE scale, 2 = load cell (locked at shot start)
const float loadCellCalFactor = -642.9802;  // negative = your bench "-1 *" sign flip built in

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

void handleAdjust() {
  String var = server.arg("var");
  int val = server.arg("val").toInt();

  if (var == "preinftime") {
    preinftime = constrain(preinftime + val, 0, 20);
    pumppower = basePumpPowerForSetpoint(PrePressureSetpoint);
  }  
  else if (var == "bloomtime") {
    bloomtime = constrain(bloomtime + val, 0, 20);
  }
  else if (var == "Pause") {
    light.setBrightness(0);
  }
  else if (var == "Resume") {
    light.setBrightness(pumppower);
  }
  else if (var == "setpoint") {
    setpoint = constrain(setpoint + val, 10 + offset, 96 + offset);
    setpointBoot = setpoint;
  }
  else if (var == "steam") {
    setpoint = steamSetpoint;
  }
    else if (var == "stopsteam") {
    setpoint = setpointBoot;
  }
  else if (var == "pressuresetpoint") {
    pressuresetpoint = constrain(pressuresetpoint + val, 3, 13);
    pumppower = basePumpPowerForSetpoint(pressuresetpoint);
  }
  else if (var == "targetweight") {
    targetWeight = constrain(targetWeight + val, 0, 100);
  }
  else if (var == "weightoffset") {
    weightOffset = constrain(weightOffset + val, 0, 20);
  }
  else if (var == "prepressure") {
    PrePressureSetpoint = constrain(PrePressureSetpoint + val, 1, 9);
  }
  else if (var == "tare") {
      tareRequested = true;
      loadCellTareRequested = true;
  }
  server.send(200, "text/plain", "OK");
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
  
  StaticJsonDocument<512> doc;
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

void setupServerRoutes() {

  server.on("/upload", HTTP_POST, []() {
    // This runs *after* handleUpload finishes
    server.sendHeader("Location", "/upload.html?success=1");
    server.send(303);
  }, handleUpload);

  server.on("/", HTTP_GET, []() {
    File file = SD.open("/index.html");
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

    StaticJsonDocument<512> doc;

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
    steamSetpoint = newSteam + offset;
    PIDonly       = doc["PIDonly"] | PIDonly;

    Log.println(fixed ? "Config saved (some values reset to defaults)" : "Config saved");

    server.send(200, "text/plain", fixed ? "Saved (some values reset to defaults)" : "Saved");

  });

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
    StaticJsonDocument<512> doc;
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
    WiFi.config(WiFi.localIP(), IPAddress(0,0,0,0), WiFi.subnetMask(), IPAddress(0,0,0,0));
    Log.println("IP:  " + WiFi.localIP().toString());
    Log.println("GW:  " + WiFi.gatewayIP().toString());
    Log.println("DNS: " + WiFi.dnsIP().toString());  
  }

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
// ===== BLE Scale (KP2048B) =====

bool isScaleName(const std::string& name) {
  return name.rfind("blackcoffee", 0) == 0 ||
         name.rfind("my_scale", 0) == 0 ||
         name.rfind("MY_SCALE", 0) == 0;
}

void scaleNotify(NimBLERemoteCharacteristic* c, uint8_t* d, size_t len, bool isNotify) {
  if (len < 15) return;
  bool neg = ((d[2] >> 4) == 0x8 || (d[2] >> 4) == 0xC);
  int32_t raw = ((uint32_t)(d[3] & 0x0F) << 24) | ((uint32_t)d[4] << 16) | ((uint32_t)d[5] << 8) | d[6];
  scaleWeight = (neg ? -raw : raw) / 1000.0f;
}

class ScaleScanCallbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    if (scaleTarget || !dev->haveName() || !isScaleName(dev->getName())) return;
    NimBLEDevice::getScan()->stop();
    scaleTarget = new NimBLEAdvertisedDevice(*dev);
  }
};

bool connectScale(NimBLEAdvertisedDevice* dev) {
  scaleClient = NimBLEDevice::createClient();
  if (!scaleClient->connect(dev)) return false;
  NimBLERemoteService* svc = scaleClient->getService(SCALE_SERVICE_UUID);
  if (!svc) return false;
  NimBLERemoteCharacteristic* data = svc->getCharacteristic(SCALE_DATA_UUID);
  scaleWriteChar = svc->getCharacteristic(SCALE_WRITE_UUID);
  if (!data || !data->canNotify() || !scaleWriteChar) return false;
  data->subscribe(true, scaleNotify);
  return true;
}

void scaleCleanup() {
  if (scaleClient) { NimBLEDevice::deleteClient(scaleClient); scaleClient = nullptr; }
  scaleWriteChar = nullptr;
  scaleConnected = false;
  scaleWeight = 0;
}

void scaleTask(void* param) {
  for (;;) {
    if (scaleTarget) {
      NimBLEAdvertisedDevice* dev = scaleTarget;
      if (connectScale(dev)) {
        scaleConnected = true;
        beepBuzzer(1, 200, 0);
      } else scaleCleanup();
      delete dev;
      scaleTarget = nullptr;
    }
    else if (!scaleConnected && !NimBLEDevice::getScan()->isScanning()) {
      NimBLEDevice::getScan()->start(0, false);
    }

    if (scaleConnected && (!scaleClient || !scaleClient->isConnected())) {
      scaleCleanup();
      beepBuzzer(3, 200, 200);
    }

    if (tareRequested) {
      tareRequested = false;
      if (scaleConnected && scaleWriteChar) {
        uint8_t cmd[20] = {0xAC, 0x40};
        cmd[18] = 0xD2; cmd[19] = 0xD2;
        scaleWriteChar->writeValue(cmd, sizeof(cmd), false);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}
/*
Bluetooth Scale Intigration Code END
*/

// ===== Load cell task (read-only for now) =====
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
}

void debugStatus() {
  if (!dbgStatusOn) return;
  unsigned long now = millis();
  if (now - lastDbgTime < DBG_INTERVAL) return;
  lastDbgTime = now;
  Log.printf("[dbg] T %.1f/%.1f C out %.0f%s | P %.2f/%d bar pump %d | shot %d %.1fs | w %.1f g src %d | heap %u\n",
                input, setpoint, output, probeFault ? " PROBE FAULT" : "",
                currentPressure, PressureTarget, pumppower,
                acDetected, elapsedTime / 1000.0,
                weightSource == 2 ? loadCellWeight : scaleWeight, weightSource,
                ESP.getFreeHeap());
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
 
  // OTA Setup
  ArduinoOTA.setHostname("Discreet"); // Set a unique hostname
  ArduinoOTA.setPassword("discreet"); // Optional: Set a password for security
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
  
  if (MDNS.begin("discreet")) {
    Log.println("mDNS started - access at http://discreet.local");
  }
  
  // BLE scale START
  NimBLEDevice::init("");
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(new ScaleScanCallbacks());
  scan->setInterval(45);
  scan->setWindow(15);
  scan->setActiveScan(true);
  xTaskCreate(scaleTask, "scale", 6144, NULL, 1, NULL);
  // BLE scale END

  // Load cell START
  loadCell.begin(HX_DT, HX_SCK);
  loadCell.set_scale(loadCellCalFactor);
  xTaskCreatePinnedToCore(loadCellTask, "loadcell", 4096, NULL, 1, NULL, 0);
  // Load cell END

  printConfig();

  delay(2000); //delay before anything starts happening.
  //setpoint = 10; // OVERIDE FOR DEVELOPMENT

}

void loop() {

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

      // --- PRE-INFUSION ---
      if (preinftime > 0 && actime < preinftime) {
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
            if (scaleChecked && (weightSource == 1 || (weightSource == 2 && loadCellValid)) && elapsedTime > 1500 && activeWeight >= targetWeight - weightOffset) {
        weightReached = true;
        weightReachedTime = millis();   // <-- add
        pumppower = 0;
        light.setBrightness(pumppower);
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