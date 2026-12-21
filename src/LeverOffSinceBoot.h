#pragma once

#include <stdint.h>

class LeverOffSinceBoot {
public:
  static const uint16_t OFF_READS = 100;

  bool allowsShot(bool syncLevel) {
    if (seenOff) return syncLevel == false;
    if (syncLevel == false) {
      onAtBoot = true;
      offReads = 0;
    } else if (++offReads >= OFF_READS) {
      seenOff = true;
    }
    return false;
  }

  bool leverWasOnAtBoot() const { return onAtBoot; }

private:
  bool seenOff = false;
  bool onAtBoot = false;
  uint16_t offReads = 0;
};
