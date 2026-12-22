#pragma once

// LOAD_CELL=1 builds the HX711 load cell under the drip tray as a fallback weight
// source when no Bluetooth scale is connected. Off by default: the Bluetooth scale
// is the only weight source and the HX711 library is not needed.
//   build with -DLOAD_CELL=1
#ifndef LOAD_CELL
#define LOAD_CELL 0
#endif

// Everything goes through `Log` (WebLog.h): the UART as before, plus a RAM buffer
// shown at http://discreet.local/log, so the assembled machine can be debugged
// without a USB cable.
// Always on: a one-off warning when the thermocouple goes invalid (the heater is
// forced off and the UI only shows an odd temperature) and a [cfg] summary at boot.
// The [dbg] status line every DBG_INTERVAL ms can be switched on from the /log page;
// SERIAL_DEBUG starts with it on and adds the load cell trace.
//   build with -DSERIAL_DEBUG=1 (and optionally -DDBG_INTERVAL=250)
#ifndef SERIAL_DEBUG
#define SERIAL_DEBUG 0
#endif
#ifndef DBG_INTERVAL
#define DBG_INTERVAL 1000
#endif

// BUZZER_MUTE silences the buzzer for bench debugging: every beep is logged to
// serial instead. Build with -DBUZZER_MUTE=1.
#ifndef BUZZER_MUTE
#define BUZZER_MUTE 0
#endif

#ifndef SHOT_TEST
#define SHOT_TEST 0
#endif

#ifndef SELFTEST_STALL
#define SELFTEST_STALL 0
#endif
