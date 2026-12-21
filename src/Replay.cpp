#include "Replay.h"

#include <ArduinoJson.h>

#include "Heater.h"
#include "ProfileStore.h"
#include "ReplayBody.h"
#include "Shot.h"
#include "Steam.h"
#include "WebLog.h"

static_assert(replaybody::RECIPE_LIMITS[5].hi == TARGET_WEIGHT_MAX, "replay target weight limit");

static const size_t MAX_BODY = 40000;

static ReplayMode mode = REPLAY_NONE;
static bool armed = false;
static bool running = false;
static ShotRecipe recipe;
static prof::Profile profile;
static ManualTrace trace;

double brewSetpoint() {
  return armed || running ? recipe.brewTemp + offset : setpointBoot;
}

static void disarm() {
  armed = false;
  running = false;
  mode = REPLAY_NONE;
  if (!steamMode) setpoint = setpointBoot;
}

static String readRecipe(JsonObjectConst r) {
  if (r.isNull()) return "recipe missing";
  float v[replaybody::RECIPE_FIELDS];
  for (int i = 0; i < replaybody::RECIPE_FIELDS; i++) {
    const replaybody::Limit &l = replaybody::RECIPE_LIMITS[i];
    JsonVariantConst x = r[l.key];
    v[i] = x.is<float>() ? x.as<float>() : NAN;
    if (!replaybody::recipeValueOk(l, v[i]))
      return String("recipe.") + l.key + " missing or out of range (" + String(l.lo, 0) + "-" +
             String(l.hi, 0) + (l.whole ? ", whole number)" : ")");
  }
  recipe.brewTemp = v[0];
  recipe.pressure = (int)v[1];
  recipe.preinfusion = (int)v[2];
  recipe.prePressure = (int)v[3];
  recipe.bloom = (int)v[4];
  recipe.targetWeight = v[5];
  recipe.weightOffset = v[6];
  return "";
}

String replayArm(const String &body) {
  replayCancel();
  if (body.length() < 2 || body.length() > MAX_BODY) return "Empty or too large";
  const char *begin = body.c_str(), *end = begin + body.length();
  const char *traceAt = replaybody::findTopKey(begin, end, "manualTrace");
  if (replaybody::isNullValue(traceAt, end)) traceAt = nullptr;

  bool hasProfile;
  {
    StaticJsonDocument<96> filter;
    filter["of"] = true;
    filter["label"] = true;
    filter["recipe"] = true;
    filter["profileDoc"] = true;
    DynamicJsonDocument doc(profstore::DOC_SIZE);
    if (!doc.capacity()) return "Out of memory";
    DeserializationError e = deserializeJson(doc, begin, body.length(), DeserializationOption::Filter(filter));
    if (e) return String("Invalid JSON: ") + e.c_str();
    JsonObjectConst o = doc.as<JsonObjectConst>();
    if (o.isNull()) return "Body must be a JSON object";
    if (!o["of"].is<int32_t>() || o["of"].as<int32_t>() < 0) return "of missing";
    String err = readRecipe(o["recipe"]);
    if (err.length()) return err;
    recipe.replayOf = o["of"].as<int32_t>();
    profstore::copyName(recipe.replayLabel, o["label"] | "");
    if (!recipe.replayLabel[0]) snprintf(recipe.replayLabel, sizeof(recipe.replayLabel), "#%ld", (long)recipe.replayOf);
    JsonObjectConst p = o["profileDoc"];
    hasProfile = !p.isNull();
    if (hasProfile && traceAt) return "profileDoc and manualTrace together";
    if (hasProfile) {
      err = profstore::parse(p, profile);
      if (err.length()) return "profileDoc: " + err;
    }
  }
  if (traceAt) {
    trace.clear();
    const char *err = replaybody::parseTrace(traceAt, end, trace);
    if (err) {
      trace.clear();
      return err;
    }
  }

  mode = hasProfile ? REPLAY_PROFILE : traceAt ? REPLAY_MANUAL : REPLAY_CLASSIC;
  if (mode == REPLAY_PROFILE) strlcpy(recipe.profile, profile.name, sizeof(recipe.profile));
  else if (mode == REPLAY_MANUAL) strlcpy(recipe.profile, "Manual", sizeof(recipe.profile));
  else recipe.profile[0] = '\0';
  armed = true;
  if (!steamMode) setpoint = brewSetpoint();
  Log.printf("[replay] armed: '%s' (shot %ld, %s, %.0f C)\n", recipe.replayLabel, (long)recipe.replayOf,
             mode == REPLAY_PROFILE ? profile.name : mode == REPLAY_MANUAL ? "manual curve" : "classic",
             recipe.brewTemp);
  return "";
}

void replayCancel() {
  if (!armed) return;
  disarm();
  Log.println("[replay] cancelled");
}

bool replayArmed() { return armed; }

const char *replayLabel() { return recipe.replayLabel; }

void replayShotStarted() {
  if (!armed) return;
  armed = false;
  running = true;
  Log.printf("[replay] shot starts: '%s'\n", recipe.replayLabel);
}

void replayShotEnded() {
  if (!running) return;
  disarm();
  Log.println("[replay] shot over, back to the brew screen's temperature");
}

ReplayMode replayMode() { return running ? mode : REPLAY_NONE; }
const ShotRecipe &replayRecipe() { return recipe; }
prof::Profile &replayProfile() { return profile; }
ManualTrace &replayTrace() { return trace; }
