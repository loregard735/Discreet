#pragma once

#include <NimBLEDevice.h>

void bleBegin();

bool bleStarted();

bool bleIsScaleAddress(const NimBLEAddress& addr);
void bleRememberScale(const NimBLEAddress& addr);
