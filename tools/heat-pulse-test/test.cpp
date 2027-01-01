#include "HeatPulse.h"
#include <cstdio>
#include <initializer_list>

using namespace prof;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static bool near(double a, double b) { return fabs(a - b) <= 0.01; }

static Phase ph(Control c, float to, float limit = NAN, Curve cv = CURVE_FLAT, float from = NAN) {
  Phase p{};
  p.control = c; p.curve = cv; p.from = from; p.to = to; p.limit = limit;
  return p;
}
static Phase ex(Phase p, ExitKind k, float v) {
  p.exits[p.nExits++] = {(uint8_t)k, false, v};
  return p;
}
static Profile profile(std::initializer_list<Phase> phases) {
  Profile p{};
  for (auto &x : phases) p.phases[p.nPhases++] = x;
  return p;
}

static void extractionPhases() {
  CHECK(heat::extracts(ph(CTRL_PRESSURE, 9)));
  CHECK(!heat::extracts(ph(CTRL_PRESSURE, 4)));
  CHECK(heat::extracts(ph(CTRL_PRESSURE, 9, NAN, CURVE_BELL, 2)));
  CHECK(heat::extracts(ph(CTRL_PRESSURE, 3, NAN, CURVE_LINEAR, 9)));
  CHECK(!heat::extracts(ph(CTRL_PRESSURE, 3, NAN, CURVE_FLAT, 9)));
  CHECK(!heat::extracts(ph(CTRL_PRESSURE, 3, NAN, CURVE_LINEAR)));
  CHECK(heat::extracts(ph(CTRL_PRESSURE, 9, NAN, CURVE_LINEAR)));
  CHECK(heat::extracts(ph(CTRL_FLOW, 2, 9)));
  CHECK(heat::extracts(ph(CTRL_FLOW, 2)));
  CHECK(!heat::extracts(ph(CTRL_FLOW, 2, 3)));
  CHECK(heat::extracts(ph(CTRL_POWER, 100, 9)));
  CHECK(!heat::extracts(ph(CTRL_PAUSE, 0)));
  CHECK(!heat::extracts(ph(CTRL_END, 0)));
}

static void prediction() {
  Phase pre = ex(ex(ph(CTRL_PRESSURE, 2), EX_WEIGHT, 0.5), EX_PHASE_TIME, 25);
  Phase bloom = ex(ph(CTRL_PAUSE, 0), EX_PHASE_TIME, 30);
  Phase rise = ex(ph(CTRL_POWER, 100, 9), EX_PRESSURE, 6);
  Profile p = profile({pre, bloom, rise});
  CHECK(near(heat::secsToExtraction(p, 0, 10, 10), 45));
  CHECK(near(heat::secsToExtraction(p, 1, 28, 40), 2));
  CHECK(heat::secsToExtraction(p, 2, 0, 42) == 0);
  CHECK(isnan(heat::secsToExtraction(p, -1, 0, 0)));

  Profile shotTime = profile({ex(ph(CTRL_PAUSE, 0), EX_SHOT_TIME, 20), rise});
  CHECK(near(heat::secsToExtraction(shotTime, 0, 12, 12), 8));
  Profile both = profile({ex(ex(ph(CTRL_PAUSE, 0), EX_SHOT_TIME, 20), EX_PHASE_TIME, 15), rise});
  CHECK(near(heat::secsToExtraction(both, 0, 12, 12), 3));
  Profile laterShotTime = profile({bloom, ex(ph(CTRL_PRESSURE, 2), EX_SHOT_TIME, 40), rise});
  CHECK(near(heat::secsToExtraction(laterShotTime, 0, 10, 10), 30));

  Profile weightOnly = profile({ex(ph(CTRL_PRESSURE, 2), EX_WEIGHT, 1), rise});
  CHECK(isnan(heat::secsToExtraction(weightOnly, 0, 5, 5)));
  Profile gentle = profile({pre, bloom});
  CHECK(isnan(heat::secsToExtraction(gentle, 0, 5, 5)));
}

static void pulses() {
  heat::HeatPulses h;
  CHECK(h.on(0, 10, 1, 0, 3));
  CHECK(h.on(999, 9, 1, 0, 3));
  CHECK(!h.on(1000, 9, 1, 0, 3));
  CHECK(!h.on(9900, 0.1f, 1, 0, 3));
  CHECK(h.on(10000, 0, 1, 0, 3));
  CHECK(h.on(12999, 0, 1, 0, 3));
  CHECK(!h.on(13000, 0, 1, 0, 3));
  CHECK(!h.on(30000, 0, 1, 0, 3));

  h.reset();
  CHECK(!h.on(1900, 8.1f, 1, 8, 3));
  CHECK(h.on(2000, 8, 1, 8, 3));
  CHECK(!h.on(5000, 5, 1, 8, 3));
  CHECK(!h.on(10000, 0, 1, 8, 3));

  h.reset();
  CHECK(!h.on(5000, NAN, 1, 8, 3));
  CHECK(h.on(8000, 0, 1, 8, 3));
  CHECK(h.on(9000, NAN, 1, 8, 3));
  CHECK(!h.on(11000, NAN, 1, 8, 3));

  h.reset();
  CHECK(h.on(0, 0, 1, 0, 3));
  CHECK(!h.on(3000, 0, 1, 0, 3));

  h.reset();
  CHECK(!h.on(0, 0, 0, 0, 0));
}

static void flowHeat() {
  CHECK(heat::flowHeat255(NAN, 90, 80) == 0);
  CHECK(heat::flowHeat255(0, 90, 80) == 0);
  CHECK(heat::flowHeat255(1.5f, 90, 0) == 0);
  CHECK(heat::flowHeat255(1.5f, 20, 80) == 0);
  CHECK(fabsf(heat::flowHeat255(1.5f, 90, 100) - 76.0f) < 0.5f);
  CHECK(fabsf(heat::flowHeat255(1.5f, 90, 80) - 60.8f) < 0.5f);
  CHECK(heat::flowHeat255(50, 90, 100) == heat::flowHeat255(4, 90, 100));
  CHECK(heat::flowHeat255(4, 140, 150) == 255);
}

static void steamFullPower() {
  CHECK(heat::steamFullPower(true, 145, 152));
  CHECK(heat::steamFullPower(true, 151.75, 152));
  CHECK(heat::steamFullPower(true, 152.75, 152));
  CHECK(!heat::steamFullPower(true, 153, 152));
  CHECK(!heat::steamFullPower(true, NAN, 152));
  CHECK(!heat::steamFullPower(false, 145, 152));
}

int main() {
  extractionPhases();
  prediction();
  pulses();
  flowHeat();
  steamFullPower();
  printf(fails ? "\n%d FAILED\n" : "\nall ok\n", fails);
  return fails ? 1 : 0;
}
