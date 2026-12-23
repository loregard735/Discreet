#pragma once

#include <NimBLEDevice.h>

void bleBegin();

bool bleStarted();

bool bleIsScaleAddress(const NimBLEAddress& addr);
void bleRememberScale(const NimBLEAddress& addr);

const ble_addr_t* bleStorePeer(int objType, const ble_store_value* v);

// Prints what the bond-store callback did; call from a normal task.
void bleLogPending();
