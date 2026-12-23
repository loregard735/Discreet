#include "Replay.h"

#include <ArduinoJson.h>

#include "Heater.h"
#include "ProfileStore.h"
#include "ReplayBody.h"
#include "ReplayState.h"
#include "Shot.h"
#include "Steam.h"
#include "WebLog.h"

static_assert(replaybody::RECIPE_LIMITS[5].hi == TARGET_WEIGHT_MAX, "replay target weight limit");

static const size_t MAX_BODY = 40000;

static ReplayMode mode = REPLAY_NONE;
static ReplayState state;
static ShotRecipe recipe;
static prof::Profile profile;
static ManualTrace trace;

double brewSetpoint() {
  return state.armed || state.running ? recipe.brewTemp + offset : setpointBoot;
}

static void disarm() {
  state.clear();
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

static ReplayMode parsed = REPLAY_NONE;

String replayParse(const char *body, size_t len) {
  parsed = REPLAY_NONE;
  if (len < 2 || len > MAX_BODY) return "Empty or too large";
  const char *begin = body, *end = begin + len;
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
    DeserializationError e = deserializeJson(doc, begin, len, DeserializationOption::Filter(filter));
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

  parsed = hasProfile ? REPLAY_PROFILE : traceAt ? REPLAY_MANUAL : REPLAY_CLASSIC;
  if (parsed == REPLAY_PROFILE) strlcpy(recipe.profile, profile.name, sizeof(recipe.profile));
  else if (parsed == REPLAY_MANUAL) strlcpy(recipe.profile, "Manual", sizeof(recipe.profile));
  else recipe.profile[0] = '\0';
  return "";
}

void replayCommit() {
  if (parsed == REPLAY_NONE) return;
  mode = parsed;
  parsed = REPLAY_NONE;
  state.arm();
  if (!steamMode) setpoint = brewSetpoint();
  Log.printf("[replay] armed: '%s' (shot %ld, %s, %.0f C)\n", recipe.replayLabel, (long)recipe.replayOf,
             mode == REPLAY_PROFILE ? profile.name : mode == REPLAY_MANUAL ? "manual curve" : "classic",
             recipe.brewTemp);
}

void replayCancel() {
  if (!state.armed) return;
  disarm();
  Log.println("[replay] cancelled");
}

bool replayArmed() { return state.armed; }

const char *replayLabel() { return recipe.replayLabel; }

void replayShotStarted() {
  if (!state.armed) return;
  state.shotStarted();
  Log.printf("[replay] shot starts: '%s'\n", recipe.replayLabel);
}

void replayShotEnded(bool saved) {
  if (!state.running) return;
  if (!state.shotEnded(saved)) {
    Log.printf("[replay] shot too short to be saved, still armed: '%s'\n", recipe.replayLabel);
    return;
  }
  disarm();
  Log.println("[replay] shot over, back to the brew screen's temperature");
}

ReplayMode replayMode() { return state.running ? mode : REPLAY_NONE; }
const ShotRecipe &replayRecipe() { return recipe; }
prof::Profile &replayProfile() { return profile; }
ManualTrace &replayTrace() { return trace; }
