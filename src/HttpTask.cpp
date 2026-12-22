#include "HttpTask.h"

#include <ArduinoOTA.h>

#include "WebLog.h"
#include "WebUi.h"
#include "WifiLink.h"

volatile bool otaActive = false;

namespace {

const uint32_t STACK_BYTES = 8192;
const UBaseType_t PRIORITY = 1;
const BaseType_t CORE = 0;

TaskHandle_t httpTask = nullptr;

void serve(void *) {
  for (;;) {
    wifiWindowLoop();
    wifiKeepAlive();
    if (!wifiWindowClosed()) {
      ArduinoOTA.handle();
      server.handleClient();
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

}

void httpTaskBegin() {
  if (httpTask) return;
  server.begin();
  Log.println("HTTP server started.");
  xTaskCreatePinnedToCore(serve, "http", STACK_BYTES, nullptr, PRIORITY, &httpTask, CORE);
}

TaskHandle_t httpTaskHandle() { return httpTask; }
