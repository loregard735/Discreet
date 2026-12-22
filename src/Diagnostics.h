#pragma once

#include <Arduino.h>
#include <esp_system.h>

#include "BuildOptions.h"
#include "WebLog.h"

extern uint32_t logBootId;   // random per boot, lets the /log page notice a restart
extern bool dbgStatusOn;

void debugStatus();
const char *resetReasonText(esp_reset_reason_t r);
void rebootIfLoopStallsSoHeaterCannotStayOn();

void logStackHeadroom();

#if SELFTEST_STALL
extern volatile uint32_t testStallMs;
void stallIfTestAsked();
#endif

void crumb(const char *where);
void crumbRequest(const char *uri);
void logCrumbsAfterReset(esp_reset_reason_t r);
void logCoreDump();
