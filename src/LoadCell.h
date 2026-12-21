#pragma once
// The flags below exist in every build so the shot logic compiles unchanged;
// without LOAD_CELL loadCellValid stays false and weightSource is never 2.

extern volatile float loadCellWeight;          // smoothed grams
extern volatile bool loadCellValid;            // true only while samples are arriving
extern volatile bool loadCellTareRequested;

void loadCellBegin();   // starts the load cell task; does nothing without LOAD_CELL
