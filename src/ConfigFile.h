#pragma once

#include <ArduinoJson.h>

extern bool configLoaded;   // config.json was read from the SD card

void startSD();
void loadSDConfig();

// Recipe changed from the web page: saved to config.json a few seconds after the
// last change (see saveRecipeIfChanged), so it is the default at the next boot.
void recipeChanged();
void saveRecipeIfChanged();

// Returns the posted value for `key` if it is a number within lo..hi.
// A missing key keeps the current value; anything out of range becomes `def`.
// The clean value is written back into the document so the saved file holds it too.
float cfgValue(JsonDocument &doc, const char *key, float lo, float hi,
               float def, float current, bool &fixed);

// What the firmware is actually running with, read back from the live objects
// rather than from config.json.
void printConfig();
