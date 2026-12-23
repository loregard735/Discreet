#include "Diagnostics.h"

#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <esp_core_dump.h>

#include "BleCore.h"
#include "BleLink.h"
#include "BleScale.h"
#include "BuildOptions.h"
#include "Heater.h"
#include "HttpTask.h"
#include "LoadCell.h"
#include "Profiles.h"
#include "Pump.h"
#include "Shot.h"
#include "Storage.h"

WebLog Log;
uint32_t logBootId = 0;
bool dbgStatusOn = SERIAL_DEBUG;
static unsigned long lastDbgTime = 0;

static const uint32_t LOOP_WDT_S = 10;

static const uint32_t CRUMB_MAGIC = 0xC0FFEE42;
RTC_NOINIT_ATTR static uint32_t crumbMagic;
RTC_NOINIT_ATTR static char crumbWhere[24];
RTC_NOINIT_ATTR static char crumbUriText[48];
RTC_NOINIT_ATTR static uint32_t crumbMs;

class CrumbUri {
public:
  static const size_t LEN = sizeof(crumbUriText);

  explicit CrumbUri(char (&text)[LEN]) : text_(text) {}

  void set(const char *uri) {
    size_t n = strnlen(uri, LEN - 1);
    portENTER_CRITICAL(&mux_);
    memcpy(text_, uri, n);
    text_[n] = '\0';
    portEXIT_CRITICAL(&mux_);
  }

  void copy(char (&out)[LEN]) {
    portENTER_CRITICAL(&mux_);
    memcpy(out, text_, LEN - 1);
    portEXIT_CRITICAL(&mux_);
    out[LEN - 1] = '\0';
  }

private:
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  char (&text_)[LEN];
};

static CrumbUri crumbUri(crumbUriText);

void crumb(const char *where) {
  unsigned long now = millis();
  if (crumbMagic == CRUMB_MAGIC && now - crumbMs > 1500) {
    char uri[CrumbUri::LEN];
    crumbUri.copy(uri);
    Log.printf("[slow] '%s' took %lu ms (request '%s')\n", crumbWhere, now - crumbMs, uri);
  }
  strlcpy(crumbWhere, where, sizeof(crumbWhere));
  crumbMs = now;
  crumbMagic = CRUMB_MAGIC;
}

#if SELFTEST_STALL
volatile uint32_t testStallMs = 0;

void stallIfTestAsked() {
  uint32_t ms = testStallMs;
  if (!ms) return;
  testStallMs = 0;
  Log.printf("[selftest] loop() stalls for %lu ms\n", (unsigned long)ms);
  delay(ms);
}
#endif

void crumbRequest(const char *uri) { crumbUri.set(uri); }

void logCrumbsAfterReset(esp_reset_reason_t r) {
  if (crumbMagic == CRUMB_MAGIC && r != ESP_RST_POWERON && r != ESP_RST_SW) {
    char uri[CrumbUri::LEN];
    crumbUri.copy(uri);
    crumbWhere[sizeof(crumbWhere) - 1] = '\0';
    Log.printf("[crumb] before the reset: loop at '%s' (%lu ms), last request '%s'\n", crumbWhere,
               (unsigned long)crumbMs, uri);
  }
  crumbMagic = 0;
  crumbUri.set("");
  logCoreDump();
}

void logCoreDump() {
  size_t addr, size;
  if (esp_core_dump_image_get(&addr, &size) != ESP_OK) { Log.println("[coredump] none"); return; }
  static esp_core_dump_summary_t s;
  if (esp_core_dump_get_summary(&s) != ESP_OK) { Log.printf("[coredump] %u bytes, no summary\n", (unsigned)size); return; }
  Log.printf("[coredump] task '%s' pc 0x%08x cause %u vaddr 0x%08x elf %.16s bt%s:", s.exc_task, s.exc_pc,
             s.ex_info.exc_cause, s.ex_info.exc_vaddr, (const char *)s.app_elf_sha256,
             s.exc_bt_info.corrupted ? "(corrupt)" : "");
  for (uint32_t i = 0; i < s.exc_bt_info.depth && i < 16; i++) Log.printf(" 0x%08x", s.exc_bt_info.bt[i]);
  Log.println();
}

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

static const unsigned long STACK_LOG_MS = 60000;

extern TaskHandle_t loopTaskHandle;
extern "C" UBaseType_t nimble_port_freertos_get_hs_hwm(void);

static unsigned stackLeft(TaskHandle_t t) { return t ? (unsigned)uxTaskGetStackHighWaterMark(t) : 0; }

void logStackHeadroom() {
  static unsigned long last = 0;
  unsigned long now = millis();
  if (now - last < STACK_LOG_MS) return;
  last = now;
  Log.printf("[stack] bytes never used: loop %u http %u storage %u scale %u ble %u nimble_host %u\n",
             stackLeft(loopTaskHandle), stackLeft(httpTaskHandle()), stackLeft(storageTaskHandle()),
             stackLeft(scaleTaskHandle), stackLeft(bleLinkTaskHandle()),
             bleStarted() ? (unsigned)nimble_port_freertos_get_hs_hwm() : 0u);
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
