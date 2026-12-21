#pragma once

struct ReplayState {
  bool armed = false;
  bool running = false;

  void arm() { armed = true; running = false; }
  void clear() { armed = running = false; }

  void shotStarted() {
    if (!armed) return;
    armed = false;
    running = true;
  }

  bool shotEnded(bool saved) {
    if (!running) return false;
    running = false;
    armed = !saved;
    return saved;
  }
};
