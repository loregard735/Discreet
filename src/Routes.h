#pragma once

#include <string>

#include "Request.h"

extern unsigned long lastWifiPagePollAt;

// The http and ble tasks both serve through this: handlers keep static state, so one runs at a time.
comm::Response serveRequest(const comm::Request &req);
bool isRoute(const std::string &path);
comm::Response staticFile(const std::string &path);
