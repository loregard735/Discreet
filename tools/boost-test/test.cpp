// Host tests for ShotBoost.h.
//   g++ -std=c++17 -O1 -Wall -Isrc tools/boost-test/test.cpp -o /tmp/bt && /tmp/bt
#include "ShotBoost.h"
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
  CHECK(boost::extracts(ph(CTRL_PRESSURE, 9)));
  CHECK(!boost::extracts(ph(CTRL_PRESSURE, 4)));
  CHECK(boost::extracts(ph(CTRL_PRESSURE, 9, NAN, CURVE_BELL, 2)));
  CHECK(boost::extracts(ph(CTRL_PRESSURE, 3, NAN, CURVE_LINEAR, 9)));
  CHECK(!boost::extracts(ph(CTRL_PRESSURE, 3, NAN, CURVE_FLAT, 9)));
  CHECK(!boost::extracts(ph(CTRL_PRESSURE, 3, NAN, CURVE_LINEAR)));
  CHECK(boost::extracts(ph(CTRL_PRESSURE, 9, NAN, CURVE_LINEAR)));
  CHECK(boost::extracts(ph(CTRL_FLOW, 2, 9)));
  CHECK(boost::extracts(ph(CTRL_FLOW, 2)));
  CHECK(!boost::extracts(ph(CTRL_FLOW, 2, 3)));
  CHECK(boost::extracts(ph(CTRL_POWER, 100, 9)));
  CHECK(!boost::extracts(ph(CTRL_PAUSE, 0)));
  CHECK(!boost::extracts(ph(CTRL_END, 0)));
}

static void prediction() {
  Phase pre = ex(ex(ph(CTRL_PRESSURE, 2), EX_WEIGHT, 0.5), EX_PHASE_TIME, 25);
  Phase bloom = ex(ph(CTRL_PAUSE, 0), EX_PHASE_TIME, 30);
  Phase rise = ex(ph(CTRL_POWER, 100, 9), EX_PRESSURE, 6);
  Profile p = profile({pre, bloom, rise});
  CHECK(near(boost::secsToExtraction(p, 0, 10, 10), 45));
  CHECK(near(boost::secsToExtraction(p, 1, 28, 40), 2));
  CHECK(boost::secsToExtraction(p, 2, 0, 42) == 0);
  CHECK(isnan(boost::secsToExtraction(p, -1, 0, 0)));

  Profile shotTime = profile({ex(ph(CTRL_PAUSE, 0), EX_SHOT_TIME, 20), rise});
  CHECK(near(boost::secsToExtraction(shotTime, 0, 12, 12), 8));
  Profile both = profile({ex(ex(ph(CTRL_PAUSE, 0), EX_SHOT_TIME, 20), EX_PHASE_TIME, 15), rise});
  CHECK(near(boost::secsToExtraction(both, 0, 12, 12), 3));
  Profile laterShotTime = profile({bloom, ex(ph(CTRL_PRESSURE, 2), EX_SHOT_TIME, 40), rise});
  CHECK(near(boost::secsToExtraction(laterShotTime, 0, 10, 10), 30));

  Profile weightOnly = profile({ex(ph(CTRL_PRESSURE, 2), EX_WEIGHT, 1), rise});
  CHECK(isnan(boost::secsToExtraction(weightOnly, 0, 5, 5)));
  Profile gentle = profile({pre, bloom});
  CHECK(isnan(boost::secsToExtraction(gentle, 0, 5, 5)));
}

static void curve() {
  boost::ShotBoost b;
  CHECK(b.update(7000, 6, 5, 25, 5) == 0);
  CHECK(near(b.update(8000, 5, 5, 25, 5), 5));
  CHECK(near(b.update(13000, 0, 5, 25, 5), 5));
  CHECK(near(b.update(25500, 0, 5, 25, 5), 2.5));
  CHECK(b.update(38000, 0, 5, 25, 5) == 0);

  b.reset();
  CHECK(near(b.update(0, 0, 5, 25, 5), 5));
  CHECK(near(b.update(12500, 0, 5, 25, 5), 2.5));

  b.reset();
  CHECK(b.update(1000, NAN, 5, 25, 5) == 0);
  CHECK(near(b.update(8000, 0, 5, 25, 5), 5));
  CHECK(near(b.update(20500, NAN, 5, 25, 5), 2.5));
  CHECK(near(b.update(23000, 0, 5, 25, 5), 2));

  b.reset();
  CHECK(near(b.update(1000, 3, 5, 25, 5), 5));
  CHECK(b.update(2000, NAN, 5, 25, 5) == 0);

  b.reset();
  CHECK(near(b.update(0, 13, 30, 25, 5), 5));
  CHECK(b.update(0, 3, 5, 25, 0) == 0);
  CHECK(b.update(0, 3, 5, 0, 5) == 0);
}

int main() {
  extractionPhases();
  prediction();
  curve();
  printf(fails ? "\n%d FAILED\n" : "\nall ok\n", fails);
  return fails ? 1 : 0;
}
