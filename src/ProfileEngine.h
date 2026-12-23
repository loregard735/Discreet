#pragma once
// Shot profiles: up to 15 phases, each one controlling pressure, flow, pump power,
// a pause or the end of the shot, until one of its exit conditions is met.
//
// Plain C++ (no Arduino, no SD, no JSON) so tools/profile-test can run it on the PC.
// ProfileStore.h fills a Profile from /profiles/<id>.json; src/Profiles.cpp feeds Runner and
// PumpCtl with the sensors every loop and sends PumpCtl's output to the dimmer.
//
// Flow and volume come from the scale (g ≈ ml): flow is the smoothed rate of the
// weight in the cup, so it reads 0 until the coffee drips and lags about a second.

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace prof {

enum Control : uint8_t { CTRL_PRESSURE, CTRL_FLOW, CTRL_POWER, CTRL_PAUSE, CTRL_END };
// How the target moves from `from` to `to` along the phase:
//   flat   = `to` all along; linear; ease = smoothstep;
//   bell   = `from` at both ends, `to` in the middle (a gaussian bump)
enum Curve : uint8_t { CURVE_FLAT, CURVE_LINEAR, CURVE_EASE, CURVE_BELL };
// What the curve runs along: time in the phase, or the weight gained in the phase.
// The span comes from the phase's own exit: its first phase-time exit for AXIS_TIME,
// its first weight or weight-% exit for AXIS_WEIGHT.
enum Axis : uint8_t { AXIS_TIME, AXIS_WEIGHT };
enum ExitKind : uint8_t {
  EX_PHASE_TIME,   // s since the phase started
  EX_SHOT_TIME,    // s since the shot started
  EX_WEIGHT,       // g in the cup
  EX_WEIGHT_PCT,   // % of the profile's target weight
  EX_PRESSURE,     // bar
  EX_FLOW,         // g/s (≈ ml/s)
  EX_TEMP,         // C (brew temperature, probe offset already removed)
  EX_COUNT
};

static const int MAX_PHASES = 15;
static const int MAX_EXITS = 4;
static const int NAME_LEN = 32;

struct Exit {
  uint8_t kind;
  bool below;    // false: value >= x, true: value <= x
  float value;
};

struct Phase {
  char name[NAME_LEN];
  uint8_t control;
  uint8_t curve;
  uint8_t axis;
  float from;    // NAN: start from what is measured when the phase begins
  float to;      // bar, g/s or % depending on control
  float limit;   // pressure: max flow (g/s); flow and power: max pressure (bar); NAN = none
  uint8_t nExits;
  Exit exits[MAX_EXITS];
};

struct Profile {
  char name[NAME_LEN];
  float targetWeight;   // g; NAN = the one on the brew screen
  uint8_t nPhases;
  Phase phases[MAX_PHASES];
};

// What the machine measures, once per loop.
struct Sensors {
  uint32_t shotMs;
  float pressure;   // bar
  float weight;     // g, NAN without a usable scale
  float flow;       // g/s, NAN without a usable scale
  float temp;       // C, NAN on a probe fault
  float powerPct;   // pump power last sent, 0-100
};

// What the current phase asks for.
struct Command {
  uint8_t control;
  float target;     // bar (pressure), g/s (flow) or % (power)
  float limit;      // see Phase::limit
  int phase;        // index, -1 before start
  bool phaseChanged;
};

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Value of a curve at x in 0..1.
inline float shape(uint8_t curve, float from, float to, float x) {
  x = clampf(x, 0, 1);
  switch (curve) {
    case CURVE_LINEAR: return from + (to - from) * x;
    case CURVE_EASE: { float s = x * x * (3 - 2 * x); return from + (to - from) * s; }
    case CURVE_BELL: { float z = (x - 0.5f) / 0.18f; return from + (to - from) * expf(-0.5f * z * z); }
    default: return to;
  }
}

// The first exit of a kind, or nullptr.
inline const Exit *findExit(const Phase &p, uint8_t kind) {
  for (int i = 0; i < p.nExits; i++) if (p.exits[i].kind == kind) return &p.exits[i];
  return nullptr;
}

// Empty when the profile can run, otherwise what is wrong (for the web page and the log).
inline const char *validate(const Profile &p, char *buf, size_t n) {
  if (p.nPhases == 0) return "no phases";
  for (int i = 0; i < p.nPhases; i++) {
    const Phase &ph = p.phases[i];
    if (ph.control > CTRL_END) { snprintf(buf, n, "phase %d: unknown control", i + 1); return buf; }
    if (ph.curve != CURVE_FLAT && ph.control <= CTRL_POWER) {
      bool span = ph.axis == AXIS_TIME ? findExit(ph, EX_PHASE_TIME) != nullptr
                                       : (findExit(ph, EX_WEIGHT) || findExit(ph, EX_WEIGHT_PCT));
      if (!span) {
        snprintf(buf, n, "phase %d: a curve along %s needs a %s exit", i + 1,
                 ph.axis == AXIS_TIME ? "time" : "weight",
                 ph.axis == AXIS_TIME ? "phase-time" : "weight or weight-%");
        return buf;
      }
    }
    for (int k = 0; k < ph.nExits; k++)
      if (ph.exits[k].kind >= EX_COUNT || isnan(ph.exits[k].value)) {
        snprintf(buf, n, "phase %d: bad exit %d", i + 1, k + 1);
        return buf;
      }
  }
  return "";
}

class Runner {
public:
  // targetWeight: the profile's own, or the brew screen's when the profile has none.
  void start(const Profile *p, float targetWeight, const Sensors &s) {
    prof = p;
    target = targetWeight;
    idx = -1;
    done = false;
    enter(0, s);
  }

  Command update(const Sensors &s) {
    Command c{CTRL_END, 0, NAN, idx, false};
    if (!prof || done) return c;
    // One phase per call: a phase whose exits are already true is still entered.
    if (exitHit(prof->phases[idx], s)) {
      if (idx + 1 >= prof->nPhases) { done = true; return c; }
      enter(idx + 1, s);
      c.phaseChanged = true;
    }
    const Phase &ph = prof->phases[idx];
    c.phase = idx;
    c.control = ph.control;
    c.limit = ph.limit;
    if (ph.control == CTRL_END) { done = true; return c; }
    float from = isnan(ph.from) ? entryValue : ph.from;
    c.target = ph.curve == CURVE_FLAT ? ph.to : shape(ph.curve, from, ph.to, progress(ph, s));
    return c;
  }

  int phase() const { return idx; }
  bool ended() const { return done; }
  float phaseSecs(uint32_t shotMs) const { return (shotMs - enteredMs) / 1000.0f; }
  float effectiveTarget() const { return target; }

  // 0..1 along the phase's axis (public for the tests)
  float progress(const Phase &ph, const Sensors &s) const {
    if (ph.axis == AXIS_TIME) {
      const Exit *e = findExit(ph, EX_PHASE_TIME);
      if (!e || e->value <= 0) return 0;
      return clampf((s.shotMs - enteredMs) / 1000.0f / e->value, 0, 1);
    }
    if (isnan(s.weight) || isnan(entryWeight)) return 0;
    float end = NAN;
    if (const Exit *e = findExit(ph, EX_WEIGHT)) end = e->value;
    else if (const Exit *e2 = findExit(ph, EX_WEIGHT_PCT)) end = e2->value / 100.0f * target;
    if (isnan(end) || end <= entryWeight) return 1;
    return clampf((s.weight - entryWeight) / (end - entryWeight), 0, 1);
  }

private:
  const Profile *prof = nullptr;
  float target = NAN;
  int idx = -1;
  bool done = false;
  uint32_t enteredMs = 0;
  float entryWeight = NAN;
  float entryValue = 0;

  void enter(int i, const Sensors &s) {
    idx = i;
    enteredMs = s.shotMs;
    // Weight gained in the phase: count from where it stood, or from 0 without a scale yet
    entryWeight = isnan(s.weight) ? 0 : s.weight;
    const Phase &ph = prof->phases[i];
    entryValue = ph.control == CTRL_FLOW ? (isnan(s.flow) ? 0 : s.flow)
               : ph.control == CTRL_POWER ? s.powerPct
               : s.pressure;
  }

  bool exitHit(const Phase &ph, const Sensors &s) const {
    for (int i = 0; i < ph.nExits; i++) {
      const Exit &e = ph.exits[i];
      float v;
      switch (e.kind) {
        case EX_PHASE_TIME: v = (s.shotMs - enteredMs) / 1000.0f; break;
        case EX_SHOT_TIME:  v = s.shotMs / 1000.0f; break;
        case EX_WEIGHT:     v = s.weight; break;
        case EX_WEIGHT_PCT: v = isnan(target) || target <= 0 ? NAN : s.weight / target * 100.0f; break;
        // The sensor reads 0 for the first 500 ms of a shot: no pressure exits before 600 ms
        case EX_PRESSURE:   v = s.shotMs < 600 ? NAN : s.pressure; break;
        case EX_FLOW:       v = s.flow; break;
        case EX_TEMP:       v = s.temp; break;
        default:            v = NAN;
      }
      if (isnan(v)) continue;   // no scale / no probe: that exit cannot fire
      if (e.below ? v <= e.value : v >= e.value) return true;
    }
    return false;
  }
};

// Flow in the cup from the scale's weight: rate over ~200 ms windows, smoothed.
class FlowMeter {
public:
  void reset() { lastMs = 0; lastW = NAN; flow = 0; }
  // Returns g/s; NAN while weight is NAN.
  float update(uint32_t ms, float w) {
    if (isnan(w)) { lastW = NAN; return NAN; }
    if (isnan(lastW)) { lastW = w; lastMs = ms; return flow; }
    uint32_t dt = ms - lastMs;
    if (dt < 200) return flow;
    float inst = (w - lastW) * 1000.0f / dt;
    flow = 0.7f * flow + 0.3f * (inst > 0 ? inst : 0);
    lastW = w;
    lastMs = ms;
    return flow;
  }
  float value() const { return flow; }

private:
  uint32_t lastMs = 0;
  float lastW = NAN;
  float flow = 0;
};

// Turns a Command into the dimmer's 0-255. Call it every PERIOD_MS.
// Pressure follows the classic brew logic: full power to fill, then a power from the
// pump's table for that pressure plus a slow trim, and a cut above target + 0.3 bar.
// Flow drives a pressure target up or down (flow through the puck rises with pressure).
class PumpCtl {
public:
  static const uint32_t PERIOD_MS = 50;
  static constexpr float SAFETY_BAR = 11.5f;   // sensor reads up to 12
  static constexpr float FLOW_GAIN = 0.6f;     // bar per second per g/s of flow error
  static constexpr float FLOW_DEFAULT_MAX_BAR = 9.0f;

  void reset() { trim = 0; ticks = 0; flowP = NAN; capP = NAN; lastPhase = -1; }

  int update(const Command &c, const Sensors &s) {
    if (c.phase != lastPhase) { lastPhase = c.phase; flowP = NAN; capP = NAN; }
    float dt = PERIOD_MS / 1000.0f;
    if (s.pressure > SAFETY_BAR) return 0;

    switch (c.control) {
      case CTRL_PRESSURE: {
        float tgt = c.target;
        if (!isnan(c.limit) && !isnan(s.flow)) {   // max flow: lower the pressure while above it
          if (isnan(capP)) capP = 12;
          capP += s.flow > c.limit ? -FLOW_GAIN * 2 * (s.flow - c.limit) * dt : 1.0f * dt;
          capP = clampf(capP, 0, 12);
          if (tgt > capP) tgt = capP;
        }
        return pressure(tgt, s.pressure);
      }
      case CTRL_FLOW: {
        float maxP = isnan(c.limit) ? FLOW_DEFAULT_MAX_BAR : c.limit;
        if (isnan(flowP)) flowP = s.pressure;
        float f = isnan(s.flow) ? 0 : s.flow;   // no scale: climbs to the pressure limit
        flowP = clampf(flowP + FLOW_GAIN * (c.target - f) * dt, 0, maxP);
        return pressure(flowP, s.pressure);
      }
      case CTRL_POWER: {
        if (!isnan(c.limit) && s.pressure > c.limit) return 0;
        return powerToDimmer(c.target);
      }
      default:
        return 0;
    }
  }

  float pressureTarget() const { return lastTarget; }

  // 0-100 % to the dimmer: below ~120 the pump does not move water.
  static int powerToDimmer(float pct) {
    if (!(pct >= 1)) return 0;
    return (int)lroundf(120 + (clampf(pct, 1, 100) - 1) * (255 - 120) / 99.0f);
  }
  static float dimmerToPower(int d) { return d < 120 ? 0 : 1 + (d - 120) * 99.0f / (255 - 120); }

  // The classic basePumpPowerForSetpoint(), interpolated so ramps move smoothly.
  static float basePower(float bar) {
    static const float P[] = {1, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    static const float D[] = {132, 140, 143, 147, 149, 153, 155, 160, 170, 190};
    if (bar <= P[0]) return D[0];
    for (int i = 1; i < 10; i++)
      if (bar <= P[i]) return D[i - 1] + (D[i] - D[i - 1]) * (bar - P[i - 1]) / (P[i] - P[i - 1]);
    return D[9];
  }

private:
  float trim = 0;
  int ticks = 0;
  float flowP = NAN, capP = NAN;
  int lastPhase = -1;
  float lastTarget = 0;

  int pressure(float tgt, float p) {
    lastTarget = tgt;
    if (tgt < 0.3f) { trim = 0; return 0; }
    if (p < tgt - 1.5f) return 255;                    // fill fast
    if (++ticks >= 4) {                                // slow trim every 200 ms
      ticks = 0;
      if (p < tgt - 0.2f) trim += 1;
      else if (p > tgt + 0.2f) trim -= 2;
      trim = clampf(trim, -30, 60);
    }
    if (p > tgt + 0.3f) return 0;                      // over: cut this tick
    return (int)clampf(basePower(tgt) + trim, 120, 255);
  }
};

}  // namespace prof
