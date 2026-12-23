#pragma once

#include <stdint.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

extern bool blePhone;

// GATT server for the phone: requests run through the same route()/staticFile() as HTTP.
// Call once from setup(), after bleBegin() and after storage and profiles are up.
void bleLinkBegin();

TaskHandle_t bleLinkTaskHandle();

// Bumped whenever the recipe, active profile, config, manual or steam mode changes; the live
// packet carries it so the phone knows to fetch again. Safe from any task, never blocks.
void bumpChangeCounter();
uint16_t changeCounter();
