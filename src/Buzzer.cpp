#include "Buzzer.h"

#include <Arduino.h>

#include "BuildOptions.h"
#include "Pins.h"
#include "WebLog.h"

void beepBuzzer(int times, int beepDuration, int pauseDuration) {

  Log.printf("[beep] %d x %d ms%s\n", times, beepDuration, BUZZER_MUTE ? " (muted)" : "");
  if (BUZZER_MUTE) return;

  for (int i = 0; i < times; i++) {
    digitalWrite(BUZZER_PIN, HIGH);  // Turn buzzer on
    delay(beepDuration);
    digitalWrite(BUZZER_PIN, LOW);   // Turn buzzer off
    delay(pauseDuration);
  }
}
