#pragma once

#include <ArduinoJson.h>

#include "ConfigRecovery.h"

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

// All three under SdLock. configFind: path is the file to read the config from (config.tmp
// if a replace stopped between remove and rename), valid only when the result is PRESENT.
cfgfile::FileState configFind(const char *&path);
// The state of config.json after renaming a lone config.tmp back to it.
cfgfile::FileState configRestoreTmp();

enum ConfigWrite { CONFIG_WRITTEN, CONFIG_SD_UNSURE, CONFIG_WRITE_FAILED };
// whenRead: the state of config.json when doc was merged from it. Nothing is written if it
// is no longer that, so a file that failed to show up earlier is never overwritten.
ConfigWrite configReplace(const JsonDocument &doc, cfgfile::FileState whenRead);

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
