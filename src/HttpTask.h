#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// True from ArduinoOTA's onStart until the board restarts or the update fails.
extern volatile bool otaActive;

// Call once from setup(), after the routes are set up.
void httpTaskBegin();

TaskHandle_t httpTaskHandle();
