#include "Diagnostics.h"

#include <esp_heap_caps.h>
#include <esp_task_wdt.h>

#include "BleScale.h"
#include "BuildOptions.h"
#include "Heater.h"
#include "LoadCell.h"
#include "Profiles.h"
#include "Pump.h"
#include "Shot.h"

WebLog Log;
uint32_t logBootId = 0;
bool dbgStatusOn = SERIAL_DEBUG;
static unsigned long lastDbgTime = 0;

static const uint32_t LOOP_WDT_S = 10;

void debugStatus() {
  if (!dbgStatusOn) return;
  unsigned long now = millis();
  if (now - lastDbgTime < DBG_INTERVAL) return;
  lastDbgTime = now;
  Log.printf("[dbg] T %.1f/%.1f C out %.0f%s | P %.2f/%.1f bar pump %d | shot %d %.1fs | w %.1f g src %d",
                input, pidTarget, output, probeFault ? " PROBE FAULT" : "",
                currentPressure, shotPressureTarget(), pumppower,
                acDetected, shotElapsedMs / 1000.0,
                weightSource == WEIGHT_LOAD_CELL ? loadCellWeight : scaleWeight, (int)weightSource);
  if (profileOn && !manualOn && acDetected) Log.printf(" | phase %d flow %.2f", profileRunner.phase() + 1, profileFlow.value());
  Log.printf(" | heap %u largest %u\n", ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

const char *resetReasonText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "power on / EN button";
    case ESP_RST_EXT:      return "reset pin";
    case ESP_RST_SW:       return "software (OTA / restart)";
    case ESP_RST_PANIC:    return "PANIC (crash)";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_DEEPSLEEP:return "deep sleep";
    case ESP_RST_BROWNOUT: return "BROWNOUT (supply dipped)";
    case ESP_RST_SDIO:     return "SDIO";
    default:               return "unknown";
  }
}

void rebootIfLoopStallsSoHeaterCannotStayOn() {
  esp_task_wdt_init(LOOP_WDT_S, true);
  enableLoopWDT();   // the core feeds it before every loop()
}
