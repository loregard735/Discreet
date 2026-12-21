#include "LoadCell.h"

#include <Arduino.h>

#include "BuildOptions.h"
#include "Pins.h"
#include "WebLog.h"

#if LOAD_CELL
#include <HX711.h>

static HX711 loadCell;
static const float loadCellCalFactor = -642.9802;  // negative = your bench "-1 *" sign flip built in
#endif

volatile float loadCellWeight = 0;
volatile bool loadCellValid  = false;
volatile bool loadCellTareRequested = false;

#if LOAD_CELL
static void loadCellTask(void* param) {
  const float ALPHA = 0.2f;
  bool first = true;
  float smoothed = 0;
  float tareOffset = 0;
  unsigned long lastSample = 0, lastDebug = 0;

  for (;;) {
    if (loadCell.is_ready()) {
      if (first) {
        loadCell.tare(10);          // blocks this task only (~1 s), not the main loop
        first = false;
        smoothed = 0;
      } else {
        float raw = loadCell.get_units(1);
        smoothed = ALPHA * raw + (1.0f - ALPHA) * smoothed;
        if (loadCellTareRequested) {
          tareOffset = smoothed;
          loadCellTareRequested = false;
        }
        loadCellWeight = smoothed - tareOffset;
        lastSample = millis();
      }
    }

    loadCellValid = !first && (millis() - lastSample < 1000);

#if SERIAL_DEBUG
    if (millis() - lastDebug >= 500) {
      lastDebug = millis();
      Log.printf("LoadCell: %.1f g  valid=%d\n", loadCellWeight, loadCellValid);
    }
#endif

    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
#endif  // LOAD_CELL

void loadCellBegin() {
#if LOAD_CELL
  loadCell.begin(HX_DT, HX_SCK);
  loadCell.set_scale(loadCellCalFactor);
  xTaskCreatePinnedToCore(loadCellTask, "loadcell", 4096, NULL, 1, NULL, 0);
#endif
}
