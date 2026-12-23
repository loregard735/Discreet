#pragma once

#include <stdint.h>
#include <math.h>

class ManualTrace {
public:
  static const uint16_t MAX_POINTS = 1200;

  void clear() { n_ = 0; hint_ = 0; }

  bool add(uint32_t t_ms, float bar) {
    if (n_ >= MAX_POINTS) return false;
    if (!(bar >= 0.0f && bar <= 9.0f)) return false;
    if (n_ > 0 && t_ms <= t_[n_ - 1]) return false;
    t_[n_] = t_ms;
    v_[n_] = bar;
    n_++;
    return true;
  }

  uint16_t size() const { return n_; }

  uint32_t endMs() const { return n_ ? t_[n_ - 1] : 0; }

  float targetAt(uint32_t t_ms) const {
    if (n_ == 0 || t_ms > t_[n_ - 1]) return NAN;
    if (t_ms <= t_[0]) return v_[0];
    uint16_t i = hint_ < n_ ? hint_ : 0;
    if (i >= n_ - 1 || t_ms < t_[i]) i = 0;
    while (i < n_ - 2 && t_ms > t_[i + 1]) i++;
    hint_ = i;
    float span = (float)(t_[i + 1] - t_[i]);
    return v_[i] + (v_[i + 1] - v_[i]) * ((float)(t_ms - t_[i]) / span);
  }

  // Same result as targetAt() without moving its search hint: for readers on other tasks.
  float peekTargetAt(uint32_t t_ms) const {
    if (n_ == 0 || t_ms > t_[n_ - 1]) return NAN;
    if (t_ms <= t_[0]) return v_[0];
    uint16_t lo = 0, hi = n_ - 1;
    while (hi - lo > 1) {
      uint16_t mid = (uint16_t)((lo + hi) / 2);
      if (t_[mid] < t_ms) lo = mid;
      else hi = mid;
    }
    float span = (float)(t_[hi] - t_[lo]);
    return v_[lo] + (v_[hi] - v_[lo]) * ((float)(t_ms - t_[lo]) / span);
  }

private:
  uint32_t t_[MAX_POINTS];
  float v_[MAX_POINTS];
  uint16_t n_ = 0;
  mutable uint16_t hint_ = 0;
};
