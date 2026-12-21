#pragma once
// One profile per file on the SD card, /profiles/<id>.json <-> prof::Profile (ProfileEngine.h).
//
// The files are written by the profile editor (profile-editor/index.html), which is not
// served by the machine: it POSTs each profile to /profile. Format of a file:
//   { "id": "0a1b2c3d",                                // ProfileIds.h; same as the file name
//     "updated": 1766300000000,                        // epoch ms, set by the editor
//     "name": "Shot 1", "targetWeight": 44,            // null = the brew screen's
//     "phases": [
//       { "name": "Pre-infusao",
//         "control": "pressure",                       // pressure|flow|power|pause|end
//                                                      // (no need for "end": after the last
//                                                      // phase the pump stops; the editor omits it)
//         "curve": "flat",                             // flat|linear|ease|bell
//         "axis": "time",                              // time|weight
//         "from": null, "to": 2,                       // from null = what is measured
//         "limit": null,                               // max flow (pressure) / max bar (flow, power)
//         "exits": [ { "type": "weight", "op": ">=", "value": 0.5 } ] } ] }
//   exit types: phaseTime shotTime weight weightPct pressure flow temp
//
// The file is kept as the editor sent it (keys this firmware does not know included).
// The selected profile's id is kept in config.json ("profileId").

#include <Arduino.h>
#include <SD.h>
#include <ArduinoJson.h>
#include "ProfileEngine.h"
#include "ProfileIds.h"
#include "ProfileJson.h"
#include "WebLog.h"

extern WebLog Log;

namespace profstore {

static const char *DIR = "/profiles";
static const char *OLD_PATH = "/profiles.json";
static const size_t DOC_SIZE = 12288;   // one profile with 15 phases fits in ~6 KB

static int indexOf(const char *s, const char *const *names, int n, int def) {
  if (!s) return def;
  for (int i = 0; i < n; i++) if (!strcmp(s, names[i])) return i;
  return -1;
}

// Names end up in the shot JSON and the log: keep printable ASCII, no quotes or backslashes.
static void copyName(char *dst, const char *src) {
  size_t k = 0;
  for (const char *p = src ? src : ""; *p && k + 1 < (size_t)prof::NAME_LEN; p++) {
    unsigned char c = *p;
    if (c >= 0x80) { dst[k++] = c; continue; }   // UTF-8 bytes pass (accents)
    if (c < ' ' || c == '"' || c == '\\') continue;
    dst[k++] = c;
  }
  // do not leave a cut UTF-8 sequence at the end
  while (k && ((unsigned char)dst[k - 1] & 0xC0) == 0xC0) k--;
  dst[k] = '\0';
}

static float numOr(JsonVariantConst v, float def) { return v.is<float>() ? v.as<float>() : def; }

// JSON object -> Profile. Returns "" or what is wrong.
static String parse(JsonObjectConst o, prof::Profile &p) {
  memset(&p, 0, sizeof(p));
  copyName(p.name, o["name"] | "");
  if (!p.name[0]) return "profile without a name";
  p.targetWeight = numOr(o["targetWeight"], NAN);
  if (!isnan(p.targetWeight) && (p.targetWeight < 1 || p.targetWeight > 100))
    return String(p.name) + ": targetWeight out of range (1-100 g)";

  JsonArrayConst phases = o["phases"];
  if (phases.size() > (size_t)prof::MAX_PHASES)
    return String(p.name) + ": more than " + prof::MAX_PHASES + " phases";
  for (JsonObjectConst f : phases) {
    prof::Phase &ph = p.phases[p.nPhases];
    String where = String(p.name) + " phase " + (p.nPhases + 1) + ": ";
    copyName(ph.name, f["name"] | "");
    int c = indexOf(f["control"], prof::CONTROL_NAMES, 5, -1);
    int cv = indexOf(f["curve"], prof::CURVE_NAMES, 4, 0);
    int ax = indexOf(f["axis"], prof::AXIS_NAMES, 2, 0);
    if (c < 0) return where + "unknown control";
    if (cv < 0) return where + "unknown curve";
    if (ax < 0) return where + "unknown axis";
    ph.control = c; ph.curve = cv; ph.axis = ax;
    ph.from = numOr(f["from"], NAN);
    ph.to = numOr(f["to"], 0);
    ph.limit = numOr(f["limit"], NAN);
    float hi = c == prof::CTRL_PRESSURE ? 12 : c == prof::CTRL_FLOW ? 10 : 100;
    if (c <= prof::CTRL_POWER && (ph.to < 0 || ph.to > hi || (!isnan(ph.from) && (ph.from < 0 || ph.from > hi))))
      return where + "value out of range (0-" + String(hi, 0) + ")";
    for (JsonObjectConst e : f["exits"].as<JsonArrayConst>()) {
      if (ph.nExits >= prof::MAX_EXITS) return where + "more than " + prof::MAX_EXITS + " exits";
      int k = indexOf(e["type"], prof::EXIT_NAMES, prof::EX_COUNT, -1);
      if (k < 0) return where + "unknown exit type";
      const char *op = e["op"] | ">=";
      if (strcmp(op, ">=") && strcmp(op, "<=")) return where + "exit op must be >= or <=";
      float v = numOr(e["value"], NAN);
      if (isnan(v)) return where + "exit without a value";
      ph.exits[ph.nExits++] = {(uint8_t)k, op[0] == '<', v};
    }
    p.nPhases++;
  }
  char buf[96];
  const char *err = prof::validate(p, buf, sizeof(buf));
  if (*err) return String(p.name) + ": " + err;
  return "";
}

static String pathFor(const char *dir, const char *id, const char *ext) {
  return String(dir) + "/" + id + ext;
}

// Loads profile `id` into p. Returns "" or why it could not.
static String load(const char *id, prof::Profile &p) {
  if (!validId(id)) return "invalid id";
  File f = SD.open(pathFor(DIR, id, ".json"), FILE_READ);
  if (!f) return "profile not found";
  DynamicJsonDocument doc(DOC_SIZE);
  if (!doc.capacity()) { f.close(); return "out of memory"; }
  DeserializationError e = deserializeJson(doc, f);
  f.close();
  if (e) return String("JSON: ") + e.c_str();
  return parse(doc.as<JsonObjectConst>(), p);
}

static String writeFile(const char *dir, const char *id, JsonVariantConst o) {
  String path = pathFor(dir, id, ".json"), tmp = pathFor(dir, id, ".tmp");
  File f = SD.open(tmp, FILE_WRITE);
  if (!f) return "cannot write the SD card";
  bool ok = serializeJson(o, f) == measureJson(o);
  f.close();
  if (!ok) { SD.remove(tmp); return "write failed"; }
  if (SD.exists(path)) SD.remove(path);
  if (!SD.rename(tmp, path)) return "rename failed";
  return "";
}

// Checks a profile sent by the editor and writes it as it came. Returns "" or what is wrong.
static String save(JsonObjectConst o) {
  static prof::Profile tmp;   // 1.5 KB, not on the web server's stack
  String err = parse(o, tmp);
  if (err.length()) return err;
  const char *id = o["id"];
  if (!validId(id)) return "id must be 8 lowercase hex characters";
  if (!SD.exists(DIR) && !SD.mkdir(DIR)) return "cannot create /profiles";
  return writeFile(DIR, id, o);
}

static bool remove(const char *id) {
  return validId(id) && SD.remove(pathFor(DIR, id, ".json"));
}

// Calls fn(id, name, updated) for each profile file, stopping when fn returns false.
template <typename Fn>
static void forEachSummary(Fn fn) {
  File dir = SD.open(DIR);
  if (!dir) return;
  if (!dir.isDirectory()) { dir.close(); return; }
  StaticJsonDocument<64> filter;
  filter["name"] = true;
  filter["updated"] = true;
  StaticJsonDocument<512> doc;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    char id[ID_LEN + 1];
    bool isProfile = !f.isDirectory() && idFromFileName(f.name(), id);
    DeserializationError e;
    if (isProfile) e = deserializeJson(doc, f, DeserializationOption::Filter(filter));
    f.close();
    if (!isProfile) continue;
    if (e) { Log.printf("[profile] %s skipped: %s\n", id, e.c_str()); continue; }
    char name[prof::NAME_LEN];
    copyName(name, doc["name"] | "");
    if (!fn((const char *)id, (const char *)name, doc["updated"] | (long long)0)) break;
  }
  dir.close();
}

// json = [{"id","name","updated"},...]
static String list(String &json) {
  json = "[";
  bool first = true;
  forEachSummary([&](const char *id, const char *name, long long updated) {
    StaticJsonDocument<192> e;
    e["id"] = id;
    e["name"] = name;
    e["updated"] = updated;
    char buf[128];
    serializeJson(e, buf, sizeof(buf));
    if (!first) json += ',';
    json += buf;
    first = false;
    return true;
  });
  json += "]";
  return "";
}

static bool findByName(const char *name, char id[ID_LEN + 1]) {
  bool found = false;
  forEachSummary([&](const char *i, const char *n, long long) {
    if (strcmp(n, name)) return true;
    strcpy(id, i);
    found = true;
    return false;
  });
  return found;
}

// Calls fn(profile JSON object) for each profile in the old /profiles.json, stopping when
// fn returns false. Returns "" or what is wrong with the file.
template <typename Fn>
static String forEachOld(Fn fn) {
  File f = SD.open(OLD_PATH, FILE_READ);
  if (!f) return "no profiles file";
  if (!f.find("\"profiles\"") || !f.find("[")) { f.close(); return "no \"profiles\" array"; }
  DynamicJsonDocument doc(DOC_SIZE);
  String err;
  while (true) {
    while (f.available() && isspace(f.peek())) f.read();
    if (!f.available() || f.peek() == ']') break;
    DeserializationError e = deserializeJson(doc, f);
    if (e) { err = String("JSON: ") + e.c_str(); break; }
    if (!fn(doc.as<JsonObject>())) break;
    if (!f.findUntil(",", "]")) break;
  }
  f.close();
  return err;
}

static void removeDir(const char *dir) {
  File d = SD.open(dir);
  if (!d) return;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String path = String(dir) + "/" + (strrchr(f.name(), '/') ? strrchr(f.name(), '/') + 1 : f.name());
    f.close();
    SD.remove(path);
  }
  d.close();
  SD.rmdir(dir);
}

// /profiles.json -> /profiles/<new id>.json, once.
static void migrate() {
  if (!SD.exists(OLD_PATH) || SD.exists(DIR)) return;
  static const char *NEW_DIR = "/profiles.new";
  removeDir(NEW_DIR);
  if (!SD.mkdir(NEW_DIR)) { Log.println("[profile] migration: cannot create /profiles.new"); return; }
  static prof::Profile tmp;
  int count = 0;
  String err = forEachOld([&](JsonObject o) {
    char id[ID_LEN + 1];
    do formatId(esp_random(), id);
    while (SD.exists(pathFor(NEW_DIR, id, ".json")));
    o["id"] = id;
    o["updated"] = 0;
    String e = validId(o["id"] | "") ? parse(o, tmp) : String("out of memory");
    if (!e.length()) e = writeFile(NEW_DIR, id, o);
    if (e.length()) Log.printf("[profile] migration: '%s' left out: %s\n", (const char *)(o["name"] | ""), e.c_str());
    else count++;
    return true;
  });
  if (err.length()) Log.printf("[profile] migration: /profiles.json: %s\n", err.c_str());
  if (!SD.rename(NEW_DIR, DIR)) { Log.println("[profile] migration: cannot rename /profiles.new"); return; }
  SD.remove("/profiles.json.bak");
  SD.rename(OLD_PATH, "/profiles.json.bak");
  Log.printf("[profile] migration: %d profiles from /profiles.json to /profiles/\n", count);
}

}  // namespace profstore
