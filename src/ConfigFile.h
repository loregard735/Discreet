#pragma once

#include <ArduinoJson.h>

extern bool configLoaded;   // config.json was read from the SD card

static const char *const CONFIG_PATH = "/config.json";
static const char *const CONFIG_TMP_PATH = "/config.tmp";
static const char *const CONFIG_BAD_PATH = "/config.bad";
constexpr size_t CONFIG_DOC_SIZE = 1536;
// The only document type that reads or merges config.json, so boot load and /saveConfig
// cannot drift apart.
struct ConfigDoc : DynamicJsonDocument {
  ConfigDoc() : DynamicJsonDocument(CONFIG_DOC_SIZE) {}
};

// Both under SdLock. The file to read the config from (config.tmp if a replace stopped
// between remove and rename), or nullptr if there is none.
const char *configReadPath();
// Renames a lone config.tmp back to config.json before a write truncates it. False if it is still lone.
bool configRestoreTmp();
// Under SdLock.
bool configReplace(const JsonDocument &doc);

void startSD();
void loadSDConfig();

// Recipe changed from the web page: saved to config.json a few seconds after the
// last change (see saveRecipeIfChanged), so it is the default at the next boot.
void recipeChanged();
void saveRecipeIfChanged();
// loop() only. /saveConfig applied its values: a recipe write queued before this is
// skipped, so it cannot put older values over the ones /saveConfig is writing.
void configApplied();

// Returns the posted value for `key` if it is a number within lo..hi.
// A missing key keeps the current value; anything out of range becomes `def`.
// The clean value is written back into the document so the saved file holds it too.
float cfgValue(JsonDocument &doc, const char *key, float lo, float hi,
               float def, float current, bool &fixed);

// What the firmware is actually running with, read back from the live objects
// rather than from config.json.
void printConfig();
