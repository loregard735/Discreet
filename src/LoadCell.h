#pragma once
extern volatile float loadCellWeight;          // smoothed grams
extern volatile bool loadCellValid;            // true only while samples are arriving
extern volatile bool loadCellTareRequested;

void loadCellBegin();   // starts the load cell task; does nothing without LOAD_CELL
