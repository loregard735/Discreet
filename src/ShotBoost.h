#pragma once

#include <math.h>
#include <stdint.h>

#include "ProfileEngine.h"

namespace boost {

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

class ShotBoost {
public:
  void reset() { extracting = false; }

  double update(uint32_t shotMs, float secsToExtraction, double leadS, double fadeS, double maxC) {
    if (!extracting && secsToExtraction <= 0) {
      extracting = true;
      extractionMs = shotMs;
    }
    if (maxC <= 0 || fadeS <= 0) return 0;
    if (!extracting) return secsToExtraction <= leadS ? maxC : 0;
    double left = 1.0 - (shotMs - extractionMs) / (fadeS * 1000.0);
    return left > 0 ? maxC * left : 0;
  }

private:
  bool extracting = false;
  uint32_t extractionMs = 0;
};

}  // namespace boost
