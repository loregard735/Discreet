#pragma once

#include <NimBLEDevice.h>

// Starts NimBLE once, from any task. A failure is final until the next power-on.
bool bleBegin();

bool bleStarted();
bool bleFailed();

bool bleIsScaleAddress(const NimBLEAddress& addr);
void bleRememberScale(const NimBLEAddress& addr);

const ble_addr_t* bleStorePeer(int objType, const ble_store_value* v);

// Prints what the bond-store callback did; call from a normal task.
void bleLogPending();
