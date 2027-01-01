#pragma once

#include <math.h>
#include <stdint.h>

#include "ProfileEngine.h"

namespace heat {

static constexpr float EXTRACTION_BAR = 4.0f;

inline bool extracts(const prof::Phase &p) {
  switch (p.control) {
    case prof::CTRL_PRESSURE:
      return p.to > EXTRACTION_BAR || (p.curve != prof::CURVE_FLAT && p.from > EXTRACTION_BAR);
    case prof::CTRL_FLOW:
    case prof::CTRL_POWER:
      return isnan(p.limit) || p.limit > EXTRACTION_BAR;
    default:
      return false;
  }
}

// 0 while extracting; NAN when the profile's times cannot tell, or it never extracts.
inline float secsToExtraction(const prof::Profile &p, int phase, float phaseSecs, float shotSecs) {
  if (phase < 0) return NAN;
  float wait = 0;
  for (int i = phase; i < p.nPhases; i++) {
    const prof::Phase &ph = p.phases[i];
    if (extracts(ph)) return wait;
    float left = NAN;
    if (const prof::Exit *e = prof::findExit(ph, prof::EX_PHASE_TIME)) left = e->value - (i == phase ? phaseSecs : 0);
    if (const prof::Exit *e = prof::findExit(ph, prof::EX_SHOT_TIME)) left = fminf(left, e->value - shotSecs - wait);
    if (isnan(left)) return NAN;
    wait += fmaxf(left, 0);
  }
  return NAN;
}

inline float flowHeat255(float gPerS, float waterC, float percent) {
  constexpr float INLET_C = 25, HEATER_W = 1370, J_PER_G_C = 4.19f, MAX_G_PER_S = 4;
  if (!(gPerS > 0) || waterC <= INLET_C) return 0;
  float watts = fminf(gPerS, MAX_G_PER_S) * J_PER_G_C * (waterC - INLET_C) * percent / 100;
  return fminf(watts / HEATER_W, 1) * 255;
}

inline bool steamFullPower(bool wandOpen, double probeC, double targetC) {
  constexpr double MAX_OVER_C = 1;
  return wandOpen && probeC < targetC + MAX_OVER_C;
}

class HeatPulses {
public:
  void reset() { extracting = false; }

  bool on(uint32_t shotMs, float secsToExtraction, double startS, double leadS, double extractionS) {
    if (!extracting && secsToExtraction <= leadS) {
      extracting = true;
      extractionPulseMs = shotMs;
    }
    if (shotMs < startS * 1000) return true;
    return extracting && shotMs - extractionPulseMs < extractionS * 1000;
  }

private:
  bool extracting = false;
  uint32_t extractionPulseMs = 0;
};

}  // namespace heat
