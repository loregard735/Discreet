#pragma once

#include <WebServer.h>

extern WebServer server;
extern unsigned long lastPagePollAt;   // last /getValues: a page is open

void setupServerRoutes();
