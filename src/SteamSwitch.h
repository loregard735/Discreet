#pragma once

#include <stdint.h>

// The sync pin is LOW only around each zero-cross, so "off" takes
// both many HIGH reads (a stalled loop makes few) and time.
class SteamSwitch {
public:
  enum Event { NOTHING, ENTER_STEAM, LEAVE_STEAM };

  static const uint32_t GESTURE_MS = 1000;
  static const uint16_t OFF_READS = 100;
  static const uint32_t OFF_MS = 60;
  static const uint32_t LEAVE_MS = 1000;

  Event update(bool syncLevel, uint32_t now, bool steamMode) {
    if (syncLevel == false) {
      bool switchedOn = !on;
      on = true;
      highReads = 0;
      lastLow = now;
      if (steamMode) {
        held = true;
        return NOTHING;
      }
      if (!switchedOn) return NOTHING;
      bool gesture = hasPreviousOn && now - previousOn < GESTURE_MS;
      hasPreviousOn = !gesture;
      previousOn = now;
      if (!gesture) return NOTHING;
      held = true;
      return ENTER_STEAM;
    }

    if (highReads < OFF_READS) highReads++;
    if (highReads < OFF_READS) return NOTHING;
    uint32_t offFor = now - lastLow;
    if (offFor >= OFF_MS) on = false;
    if (!held || offFor < LEAVE_MS) return NOTHING;
    held = false;
    return steamMode ? LEAVE_STEAM : NOTHING;
  }

  bool heldInSteam() const { return held; }

private:
  bool on = false;
  bool held = false;
  bool hasPreviousOn = false;
  uint16_t highReads = 0;
  uint32_t lastLow = 0;
  uint32_t previousOn = 0;
};
