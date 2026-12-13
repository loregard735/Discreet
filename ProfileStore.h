#pragma once
// /profiles.json on the SD card <-> prof::Profile (ProfileEngine.h).
//
// The file is written by the profile editor (profile-editor/index.html), which is not
// served by the machine: it POSTs to /saveProfiles. Format:
//   { "version": 1, "profiles": [
//     { "name": "Shot 1", "targetWeight": 44,          // null = the brew screen's
//       "phases": [
//         { "name": "Pre-infusao",
//           "control": "pressure",                      // pressure|flow|power|pause|end
//                                                       // (no need for "end": after the last
//                                                       // phase the pump stops; the editor omits it)
//           "curve": "flat",                            // flat|linear|ease|bell
//           "axis": "time",                             // time|weight
//           "from": null, "to": 2,                      // from null = what is measured
//           "limit": null,                              // max flow (pressure) / max bar (flow, power)
//           "exits": [ { "type": "weight", "op": ">=", "value": 0.5 } ] } ] } ] }
//   exit types: phaseTime shotTime weight weightPct pressure flow temp
//
// Profiles are read one at a time from the file (ArduinoJson's "one array element
// per deserializeJson" trick), so the file can hold any number of them while only
// one sits in RAM. The selected one's name is kept in config.json ("profile").

#include <Arduino.h>
#include <SD.h>
#include <ArduinoJson.h>
#include "ProfileEngine.h"
#include "WebLog.h"

extern WebLog Log;

namespace profstore {

static const char *PATH = "/profiles.json";
static const size_t DOC_SIZE = 12288;   // one profile with 15 phases fits in ~6 KB

static int indexOf(const char *s, const char *const *names, int n, int def) {
  if (!s) return def;
  for (int i = 0; i < n; i++) if (!strcmp(s, names[i])) return i;
  return -1;
}

static const char *const CONTROLS[] = {"pressure", "flow", "power", "pause", "end"};
static const char *const CURVES[] = {"flat", "linear", "ease", "bell"};
static const char *const AXES[] = {"time", "weight"};
static const char *const EXITS[] = {"phaseTime", "shotTime", "weight", "weightPct", "pressure", "flow", "temp"};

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
    int c = indexOf(f["control"], CONTROLS, 5, -1);
    int cv = indexOf(f["curve"], CURVES, 4, 0);
    int ax = indexOf(f["axis"], AXES, 2, 0);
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
      int k = indexOf(e["type"], EXITS, prof::EX_COUNT, -1);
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

// Calls fn(profile JSON object) for each profile in the file, stopping when fn returns
// false. Returns "" or what is wrong with the file.
template <typename Fn>
static String forEach(const char *path, Fn fn) {
  File f = SD.open(path, FILE_READ);
  if (!f) return "no profiles file";
  if (!f.find("\"profiles\"") || !f.find("[")) { f.close(); return "no \"profiles\" array"; }
  DynamicJsonDocument doc(DOC_SIZE);
  String err;
  while (true) {
    while (f.available() && isspace(f.peek())) f.read();
    if (!f.available() || f.peek() == ']') break;
    DeserializationError e = deserializeJson(doc, f);
    if (e) { err = String("JSON: ") + e.c_str(); break; }
    if (!fn(doc.as<JsonObjectConst>())) break;
    if (!f.findUntil(",", "]")) break;
  }
  f.close();
  return err;
}

// Loads the profile called `name` into p. Returns "" or why it could not.
static String load(const char *name, prof::Profile &p) {
  String err = "profile not found";
  String ferr = forEach(PATH, [&](JsonObjectConst o) {
    char n[prof::NAME_LEN];
    copyName(n, o["name"] | "");
    if (strcmp(n, name)) return true;
    err = parse(o, p);
    return false;
  });
  return ferr.length() ? ferr : err;
}

// Checks every profile of a file; fills `names` with a JSON array of their names.
static String check(const char *path, String &names, int &count) {
  String err;
  count = 0;
  names = "[";
  static prof::Profile tmp;   // 1.5 KB, not on the web server's stack
  String ferr = forEach(path, [&](JsonObjectConst o) {
    err = parse(o, tmp);
    if (err.length()) return false;
    String quoted = String('"') + tmp.name + '"';
    if (names.indexOf(quoted) >= 0) { err = quoted + " appears twice"; return false; }
    names += count++ ? ",\"" : "\"";
    names += tmp.name;
    names += '"';
    return true;
  });
  names += "]";
  if (ferr.length()) return ferr;
  return err;
}

}  // namespace profstore
