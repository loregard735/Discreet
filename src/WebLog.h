#pragma once
// Serial mirror for the web UI: everything printed through `Log` goes to the UART
// as before and into a RAM ring buffer that /logData serves to the /log page.
// Safe to call from any task (the BLE scale and load cell tasks print too).

#include <Arduino.h>
#include <string>

class WebLog : public Print {
public:
  static const size_t SIZE = 8192;   // bytes of history kept in RAM
  static const size_t MAX_READ = 2048;

  size_t write(uint8_t c) override { return write(&c, 1); }

  size_t write(const uint8_t *p, size_t n) override {
    Serial.write(p, n);
    portENTER_CRITICAL(&mux);
    for (size_t i = 0; i < n; i++) buf[(head + i) % SIZE] = p[i];
    head += n;
    portEXIT_CRITICAL(&mux);
    return n;
  }

  // Bytes written since `from` (the value the previous call returned).
  // Copies at most MAX_READ bytes; `dropped` says how many older ones were overwritten.
  // Returns the end of what was copied, to pass back as `from` next time.
  uint32_t readSince(uint32_t from, std::string &out, uint32_t &dropped) {
    out.resize(MAX_READ);

    portENTER_CRITICAL(&mux);
    uint32_t h = head;
    if (from > h) from = 0;                        // the board rebooted: start over
    uint32_t oldest = h > SIZE ? h - SIZE : 0;
    dropped = from < oldest ? oldest - from : 0;
    uint32_t start = from < oldest ? oldest : from;
    size_t len = h - start;
    if (len > MAX_READ) len = MAX_READ;
    for (size_t i = 0; i < len; i++) out[i] = buf[(start + i) % SIZE];
    portEXIT_CRITICAL(&mux);

    out.resize(len);
    return start + len;
  }

private:
  char buf[SIZE];
  uint32_t head = 0;   // total bytes ever written; buf holds the last SIZE of them
  portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
};

extern WebLog Log;
