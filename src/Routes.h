#pragma once

#include <string>

#include "Request.h"

extern unsigned long lastPagePollAt;

comm::Response route(const comm::Request &req);
bool isRoute(const std::string &path);
comm::Response staticFile(const std::string &path);
