// Bench test for WeightArm.h, no machine needed:
//   g++ -std=c++17 -I../../src test.cpp -o weight-arm-test && ./weight-arm-test

#include "WeightArm.h"
#include <cmath>
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* what) {
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

struct Shot {
  float cupG = 0;
  float flowStartS = 1.0;
  float flowGPerS = 2.0;
  int ackAfterMs = 750;   // -1: never
  float target = 36, offset = 4;
};

struct Result { bool armed; float stopAtCup; float carry; uint32_t armedAfter; };

static const int READING_INTERVAL_MS = 100;

static Result run(const Shot& s) {
  WeightArm arm;
  float tareAt = s.ackAfterMs < 0 ? 1e9f : s.ackAfterMs / 1000.0f;
  auto inCup = [&](float t) { return t < s.flowStartS ? 0.0f : (t - s.flowStartS) * s.flowGPerS; };
  auto reading = [&](float t) { return t < tareAt ? s.cupG + inCup(t) : inCup(t) - inCup(tareAt); };

  arm.start(0, reading(0));
  int readingsAfterAck = 0;
  for (int ms = 0; ms <= 120000; ms += READING_INTERVAL_MS) {
    float t = ms / 1000.0f;
    if (t >= tareAt) readingsAfterAck++;
    arm.observe(reading(t));
    arm.update(ms, readingsAfterAck >= 2);
    float w = arm.cupWeight(reading(t));
    if (arm.armed() && ms > 1500 && w >= s.target - s.offset) return {true, inCup(t), arm.carried(), arm.armedAfter()};
  }
  return {arm.armed(), NAN, arm.carried(), arm.armedAfter()};
}

static void expectStop(const char* name, const Shot& s) {
  Result r = run(s);
  printf("%s: armed after %u ms, carried %.1f g, pump stops with %.1f g in the cup\n",
         name, (unsigned)r.armedAfter, r.carry, r.stopAtCup);
  check(r.armed, "the weight stop is armed");
  check(fabsf(r.stopAtCup - (s.target - s.offset)) <= s.flowGPerS * 2 * READING_INTERVAL_MS / 1000.0f + 0.05f, "stops at target - offset (within two readings)");
}

int main() {
  Shot s;

  s = Shot(); s.cupG = 70.5; s.flowStartS = 9; s.flowGPerS = 1.7;
  expectStop("shot #9: cup still on the scale, tare lands at 0.75 s", s);

  s = Shot(); s.flowStartS = 1.0; s.flowGPerS = 3.2;
  expectStop("shot #10: coffee from 1 s", s);

  s = Shot(); s.flowStartS = 0.3; s.flowGPerS = 9;
  expectStop("water through an empty basket, 9 g/s from 0.3 s", s);

  s = Shot(); s.flowStartS = 0.2; s.flowGPerS = 15; s.ackAfterMs = 1200;
  expectStop("15 g/s and a slow tare (1.2 s)", s);

  s = Shot(); s.flowStartS = 6; s.flowGPerS = 0.8;
  expectStop("slow shot, 0.8 g/s", s);

  s = Shot(); s.cupG = 3; s.flowStartS = 0.2; s.flowGPerS = 6;
  expectStop("3 g left on the scale, water from 0.2 s", s);

  {
    s = Shot(); s.ackAfterMs = -1;
    Result r = run(s);
    printf("scale never confirms the tare:\n");
    check(!r.armed && std::isnan(r.stopAtCup), "the weight stop stays off");
  }
  {
    WeightArm arm;
    arm.start(0, 0);
    bool resent = false;
    for (uint32_t ms = 0; ms <= 3000; ms += READING_INTERVAL_MS) if (arm.update(ms, false) == WeightArm::RESEND_TARE) resent = true;
    printf("no confirmation:\n");
    check(resent, "the tare is sent again after 1.5 s");
    check(arm.current() == WeightArm::FAILED, "gives up at 3 s");
  }
  {
    WeightArm arm;
    arm.start(0, 0);
    arm.observe(0.4);
    arm.observe(72.4);
    arm.observe(73.0);
    arm.observe(0.2);
    arm.update(900, true);
    float cup = arm.cupWeight(0.2);
    printf("cup put down before the tare: %.1f g in the cup\n", cup);
    check(arm.armed() && cup >= 0.95f && cup <= 1.25f, "armed, the cup's 72 g not counted as coffee");
  }

  printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
  return failures ? 1 : 0;
}
