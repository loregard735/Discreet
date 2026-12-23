#pragma once

#include <stdint.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// GATT server for the phone: requests run through the same route()/staticFile() as HTTP.
// bleBegin() registers it, before any scan or connection makes the GATT table immutable.
void bleLinkRegister();

void bleLinkBegin();

TaskHandle_t bleLinkTaskHandle();

// Bumped whenever the recipe, active profile, config, manual or steam mode changes; the live
// packet carries it so the phone knows to fetch again. Safe from any task, never blocks.
void bumpChangeCounter();
uint16_t changeCounter();
