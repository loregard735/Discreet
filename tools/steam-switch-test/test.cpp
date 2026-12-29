#include "SteamSwitch.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* what) {
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

struct Bench {
  SteamSwitch sw;
  uint32_t now;
  bool steam = false;
  int entered = 0, left = 0;

  explicit Bench(uint32_t start = 5000) : now(start) {}

  void read(bool level) {
    switch (sw.update(level, now, steam)) {
      case SteamSwitch::ENTER_STEAM: steam = true; entered++; break;
      case SteamSwitch::LEAVE_STEAM: steam = false; left++; break;
      default: break;
    }
  }
  void on(uint32_t ms) {
    for (uint32_t i = 0; i < ms * 2; i++) { read(i % 16 >= 2); now += i % 2; }
  }
  void off(uint32_t ms) {
    for (uint32_t i = 0; i < ms * 2; i++) { read(true); now += i % 2; }
  }
};

int main() {
  {
    Bench b;
    b.off(2000); b.on(200); b.off(250); b.on(1);
    check(b.entered == 1, "on, off, on within 1 s: steam, as soon as it is on again");
    b.on(60000);
    check(b.steam && b.entered == 1 && b.left == 0, "  stays in steam while the pump is on");
    b.off(900);
    check(b.steam, "  not left before 1 s off");
    b.off(200);
    check(!b.steam && b.left == 1, "  pump off: back to brew");
    check(!b.sw.heldInSteam(), "  and shots are allowed again");
    b.off(5000);
    check(b.left == 1, "  left only once");
  }
  {
    Bench b;
    b.off(2000); b.on(30000); b.off(3000); b.on(30000); b.off(3000);
    check(b.entered == 0, "normal shots never enter steam");
  }
  {
    Bench b;
    b.off(2000); b.on(700); b.off(500); b.on(5000);
    check(b.entered == 0, "on, off, on in more than 1 s: a normal shot");
  }
  {
    Bench b;
    b.off(2000); b.on(800); b.off(400); b.on(200); b.off(200); b.on(100);
    check(b.entered == 1, "a slow try followed by a quick one: steam");
  }
  {
    Bench b;
    b.off(2000); b.on(100); b.now += 700; b.on(100);
    check(b.entered == 0, "a stalled loop is not a switch off");
  }
  {
    Bench b;
    b.steam = true;
    b.off(60000);
    check(b.steam, "steam from the app with the pump off stays on");
    b.on(5000); b.off(1100);
    check(!b.steam && b.left == 1, "  until the pump is switched on and off");
  }
  {
    Bench b;
    b.steam = true;
    b.on(5000); b.now += 3000; b.on(1000);
    check(b.steam, "a stalled loop does not leave steam");
  }
  {
    Bench b;
    b.steam = true;
    b.on(5000);
    b.steam = false;
    b.on(1000);
    check(b.sw.heldInSteam(), "steam turned off in the app with the pump on: still held");
    b.off(1100);
    check(!b.sw.heldInSteam() && b.left == 0, "  released when the pump goes off");
  }
  {
    Bench b;
    b.on(200); b.off(200); b.on(10);
    check(b.entered == 1, "pump on at boot: the gesture works from there");
  }
  {
    Bench b(0xFFFFFFFF - 2300);
    b.off(2000); b.on(200); b.off(250); b.on(5000); b.off(1100);
    check(b.entered == 1 && b.left == 1, "across the millis() rollover");
  }

  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
