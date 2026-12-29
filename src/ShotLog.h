#pragma once
// Extraction history on the SD card.
//
// While a shot runs, loop() calls sample() every SAMPLE_MS; the samples stay in RAM
// so the shot itself never waits on the SD card. When the shot ends, finish() marks
// it ready and loop() calls submitIfPending(), which hands the write to the storage
// task (Storage.h). That job writes, in one go:
//   /shots/<id>.json   recipe + samples [t s, weight g|null, pressure bar, temp C|null, pump 0-255, pump pressure target bar|null,
//                      heater 0-255]
//                      + with a profile: "profile" and "phaseMarks" [[t s, phase index], ...]
//   /shots/index.csv   one summary line per shot, read by history.html
// Shot ids keep counting across reboots (NVS). Shots shorter than MIN_SHOT_MS
// (a group flush) are not saved.

#include <Arduino.h>
#include <SD.h>
#include <Preferences.h>
#include <atomic>
#include <time.h>
#include "Storage.h"
#include "WebLog.h"
#include "ProfileJson.h"

extern WebLog Log;

constexpr int32_t NOT_A_REPLAY = -1;

struct ShotRecipe {
  float brewTemp;      // C
  int   pressure;      // bar
  int   preinfusion;   // s
  int   prePressure;   // bar
  int   bloom;         // s
  float targetWeight;  // g
  float weightOffset;  // g
  char  profile[32];   // shot profile name, "" = classic recipe (pressure..bloom above)
  int32_t replayOf;
  char  replayLabel[32];
};

class ShotRecorder {
public:
  static const uint32_t SAMPLE_MS = 250;
  static const uint16_t MAX_SAMPLES = 1200;   // 5 min at 4 Hz, ~24 KB
  static const uint32_t MIN_SHOT_MS = 5000;
  static const uint8_t MAX_MARKS = 16;

  void start(const ShotRecipe &r, const prof::Profile *ran, const char *ranId) {
    if (saving()) {
      Log.println("Shot: previous shot still saving, this one is not recorded");
      recording = false;
      return;
    }
    if (pending) Log.println("Shot: previous shot never reached the SD card (storage busy or out of memory), dropped");
    recipe = r;
    hasRan = ran != nullptr;
    if (hasRan) ran_ = *ran;
    strlcpy(this->ranId, ranId ? ranId : "", sizeof(this->ranId));
    count = 0;
    lastSample = 0;
    pumpStopMs = 0;
    nMarks = 0;
    armedMs = -1;
    epoch = clockValid() ? time(nullptr) : 0;
    recording = true;
    pending = false;
  }

  // t_ms since the shot started; weight NAN when there is no scale, temp NAN on a probe fault
  void sample(uint32_t t_ms, float weight, float pressure, float temp, int pump,
              float pressureTarget, uint8_t heater) {
    if (!recording || count >= MAX_SAMPLES) return;
    if (count && t_ms - lastSample < SAMPLE_MS) return;
    lastSample = t_ms;
    samples[count++] = {t_ms, weight, pressure, temp, (uint8_t)constrain(pump, 0, 255), heater, pressureTarget};
  }

  // A profile phase started at t_ms
  void phaseMark(uint32_t t_ms, int phase) {
    if (recording && nMarks < MAX_MARKS) marks[nMarks++] = {t_ms, (uint8_t)phase};
  }

  void pumpStopped(uint32_t t_ms) { if (recording && !pumpStopMs) pumpStopMs = t_ms; }
  void weightStopArmed(uint32_t t_ms) { if (recording) armedMs = t_ms; }

  bool finish(uint32_t t_ms) {
    if (!recording) return false;
    recording = false;
    durationMs = t_ms;
    if (t_ms < MIN_SHOT_MS || count < 2) {
      Log.printf("Shot: %.1f s, too short, not saved\n", t_ms / 1000.0);
      return false;
    }
    pending = true;
    return true;
  }

  // Call from loop(); does nothing unless a finished shot is waiting.
  void submitIfPending() {
    if (!pending) return;
    saving_ = true;
    if (!storageSubmit([this] {
          struct ClearOnExit {
            std::atomic<bool> &flag;
            ~ClearOnExit() { flag = false; }
          } clearSaving{saving_};
          save();
        })) {
      saving_ = false;
      return;
    }
    pending = false;
  }

  bool saving() const { return saving_; }

  bool isRecording() const { return recording; }

  // The page sends the phone's clock (the machine has no RTC and no internet).
  static void setClock(uint32_t epochSec) {
    struct timeval tv = {(time_t)epochSec, 0};
    settimeofday(&tv, nullptr);
  }
  static bool clockValid() { return time(nullptr) > 1700000000; }

private:
  void save() {
    unsigned long t0 = millis();

    if (!SD.exists("/shots") && !SD.mkdir("/shots")) {
      Log.println("Shot: cannot create /shots on the SD card");
      return;
    }
    Preferences prefs;
    prefs.begin("shots", false);
    uint32_t id = prefs.getUInt("next", 1);

    char path[32];
    snprintf(path, sizeof(path), "/shots/%lu.json", (unsigned long)id);
    File f = SD.open(path, FILE_WRITE);
    if (!f) {
      Log.printf("Shot: cannot write %s\n", path);
      prefs.end();
      return;
    }

    float finalW = lastWeight(), peakP = 0;
    for (uint16_t i = 0; i < count; i++) peakP = max(peakP, samples[i].pressure);

    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"id\":%lu,\"epoch\":%lu,\"duration\":%.1f,\"pumpStop\":%.1f,\"weight\":",
             (unsigned long)id, (unsigned long)epoch, durationMs / 1000.0, pumpStopMs / 1000.0);
    f.print(buf);
    printNum(f, finalW, 1);
    f.print(",\"weightStopArmed\":");
    printNum(f, armedMs < 0 ? NAN : armedMs / 1000.0f, 2);
    snprintf(buf, sizeof(buf),
             ",\"peakPressure\":%.1f,\"recipe\":{\"brewTemp\":%.0f,\"pressure\":%d,\"preinfusion\":%d,"
             "\"prePressure\":%d,\"bloom\":%d,\"targetWeight\":%.1f,\"weightOffset\":%.1f},",
             peakP, recipe.brewTemp, recipe.pressure, recipe.preinfusion, recipe.prePressure,
             recipe.bloom, recipe.targetWeight, recipe.weightOffset);
    f.print(buf);
    if (recipe.profile[0]) {
      f.print("\"profile\":\"");
      f.print(recipe.profile);   // ProfileStore keeps quotes and backslashes out of names
      f.print("\",\"phaseMarks\":[");
      for (uint8_t i = 0; i < nMarks; i++) {
        f.print(i ? ",[" : "[");
        f.print(marks[i].t_ms / 1000.0, 2);
        f.print(',');
        f.print(marks[i].phase);
        f.print(']');
      }
      f.print("],");
    }
    if (hasRan) {
      static char doc[6144];
      size_t n = prof::writeJson(ran_, ranId[0] ? ranId : nullptr, doc, sizeof(doc));
      if (n) {
        f.print("\"profileDoc\":");
        f.write((const uint8_t *)doc, n);
        f.print(',');
      } else {
        Log.println("Shot: profile does not fit the profileDoc buffer, not stored");
      }
    }
    if (recipe.replayOf != NOT_A_REPLAY) {
      f.print("\"replayOf\":");
      f.print(recipe.replayOf);
      f.print(",\"replayLabel\":\"");
      f.print(recipe.replayLabel);
      f.print("\",");
    }
    f.print("\"cols\":[\"t\",\"w\",\"p\",\"T\",\"pump\",\"pt\",\"heat\"],\"samples\":[");
    for (uint16_t i = 0; i < count; i++) {
      const Sample &s = samples[i];
      f.print(i ? ",[" : "[");
      f.print(s.t_ms / 1000.0, 2);
      f.print(',');
      printNum(f, s.weight, 1);
      f.print(',');
      f.print(s.pressure, 1);
      f.print(',');
      printNum(f, s.temp, 1);
      f.print(',');
      f.print(s.pump);
      f.print(',');
      printNum(f, s.pressureTarget, 1);
      f.print(',');
      f.print(s.heater);
      f.print(']');
    }
    f.print("]}\n");
    f.close();

    bool newIndex = !SD.exists("/shots/index.csv");   // size() of a file opened to append is not 0
    File idx = SD.open("/shots/index.csv", FILE_APPEND);
    if (idx) {
      if (newIndex) idx.print("id,epoch,duration,weight,target,peakPressure,brewTemp\n");
      snprintf(buf, sizeof(buf), "%lu,%lu,%.1f,", (unsigned long)id, (unsigned long)epoch, durationMs / 1000.0);
      idx.print(buf);
      if (!isnan(finalW)) idx.print(finalW, 1);   // empty field without a scale
      snprintf(buf, sizeof(buf), ",%.0f,%.1f,%.0f\n", recipe.targetWeight, peakP, recipe.brewTemp);
      idx.print(buf);
      idx.close();
    } else {
      Log.println("Shot: cannot append /shots/index.csv");
    }

    prefs.putUInt("next", id + 1);
    prefs.end();
    Log.printf("Shot #%lu saved: %.1f s, %u samples, %lu ms to write\n",
               (unsigned long)id, durationMs / 1000.0, count, millis() - t0);
  }

  struct Sample {
    uint32_t t_ms;
    float weight, pressure, temp;
    uint8_t pump, heater;
    float pressureTarget;
  };

  struct Mark {
    uint32_t t_ms;
    uint8_t phase;
  };

  Sample samples[MAX_SAMPLES];
  Mark marks[MAX_MARKS];
  uint8_t nMarks = 0;
  uint16_t count = 0;
  uint32_t lastSample = 0, durationMs = 0, pumpStopMs = 0;
  int32_t armedMs = -1;
  time_t epoch = 0;
  ShotRecipe recipe{};
  prof::Profile ran_{};
  bool hasRan = false;
  char ranId[9] = "";
  bool recording = false;
  volatile bool pending = false;
  std::atomic<bool> saving_{false};

  float lastWeight() const {
    for (int i = count - 1; i >= 0; i--) if (!isnan(samples[i].weight)) return samples[i].weight;
    return NAN;
  }

  static void printNum(Print &p, float v, int digits) {
    if (isnan(v)) p.print("null"); else p.print(v, digits);
  }
};
