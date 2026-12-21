// Bench test for LeverOffSinceBoot.h, no machine needed:
//   g++ -std=c++17 -I../../src test.cpp -o lever-off-test && ./lever-off-test

#include "LeverOffSinceBoot.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* what) {
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static const bool AC_PULSE = false;
static const bool NO_AC = true;

static bool feed(LeverOffSinceBoot& g, bool level, int reads) {
  bool allowed = false;
  for (int i = 0; i < reads; i++) allowed = g.allowsShot(level);
  return allowed;
}

int main() {
  {
    LeverOffSinceBoot g;
    check(!feed(g, AC_PULSE, 500), "lever on at boot: no shot");
  }
  {
    LeverOffSinceBoot g;
    feed(g, AC_PULSE, 50);
    bool allowed = false;
    for (int i = 0; i < 20; i++) {
      allowed |= feed(g, NO_AC, LeverOffSinceBoot::OFF_READS - 1);
      allowed |= feed(g, AC_PULSE, 1);
    }
    check(!allowed, "gaps between zero-cross pulses are not a lever off");
  }
  {
    LeverOffSinceBoot g;
    feed(g, AC_PULSE, 50);
    feed(g, NO_AC, LeverOffSinceBoot::OFF_READS);
    check(g.allowsShot(AC_PULSE), "lever switched off then on again: shot");
  }
  {
    LeverOffSinceBoot g;
    feed(g, NO_AC, LeverOffSinceBoot::OFF_READS);
    check(g.allowsShot(AC_PULSE), "lever off at boot: the first lever on is a shot");
  }
  {
    LeverOffSinceBoot g;
    check(!g.allowsShot(AC_PULSE), "lever on in the first read: no shot");
    check(g.leverWasOnAtBoot(), "  and it is reported");
  }
  {
    LeverOffSinceBoot g;
    feed(g, NO_AC, LeverOffSinceBoot::OFF_READS);
    check(!g.leverWasOnAtBoot(), "lever off at boot is not reported");
  }

  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
