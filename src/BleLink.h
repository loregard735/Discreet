#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// GATT server for the phone: requests run through the same route()/staticFile() as HTTP.
// Call once from setup(), after bleBegin() and after storage and profiles are up.
void bleLinkBegin();

TaskHandle_t bleLinkTaskHandle();
