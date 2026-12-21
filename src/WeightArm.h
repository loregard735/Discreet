#pragma once

#include <stdint.h>

class WeightArm {
public:
  enum State : uint8_t { WAITING, ARMED, FAILED };
  enum Action : uint8_t { NONE, RESEND_TARE, JUST_ARMED, JUST_FAILED };

  static const uint32_t RESEND_MS = 1500;
  static const uint32_t GIVE_UP_MS = 3000;
  static constexpr float MAX_FLOW_G_PER_S = 200;
  static constexpr float READINGS_PER_S = 10;
  static constexpr float CUP_STEP_G = MAX_FLOW_G_PER_S / READINGS_PER_S;
  static constexpr float SCALE_NOISE_G = 1;

  void start(uint32_t nowMs, float reading) {
    state = WAITING;
    startMs = nowMs;
    last = reading;
    coffee = 0;
    carry = 0;
    armedAfterMs = 0;
    resent = false;
  }

  void observe(float reading) {
    if (state != WAITING) return;
    float step = reading - last;
    last = reading;
    if (!isCupPutDown(step) && !isTareOrCupLifted(step)) coffee += step;
  }

  Action update(uint32_t nowMs, bool tareConfirmed) {
    if (state != WAITING) return NONE;
    uint32_t elapsed = nowMs - startMs;
    if (tareConfirmed) {
      float fellBeforeTare = coffee - last;
      carry = fellBeforeTare > 0 ? fellBeforeTare : 0;
      armedAfterMs = elapsed;
      state = ARMED;
      return JUST_ARMED;
    }
    if (elapsed >= GIVE_UP_MS) { state = FAILED; return JUST_FAILED; }
    if (!resent && elapsed >= RESEND_MS) { resent = true; return RESEND_TARE; }
    return NONE;
  }

  bool armed() const { return state == ARMED; }
  State current() const { return state; }
  float carried() const { return carry; }
  uint32_t armedAfter() const { return armedAfterMs; }

  float cupWeight(float reading) const { return state == ARMED ? reading + carry : reading; }

private:
  static bool isCupPutDown(float step) { return step > CUP_STEP_G; }
  static bool isTareOrCupLifted(float step) { return step < -SCALE_NOISE_G; }

  State state = FAILED;
  uint32_t startMs = 0, armedAfterMs = 0;
  float last = 0, coffee = 0, carry = 0;
  bool resent = false;
};
