#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace replaybody {

struct Limit {
  const char *key;
  float lo, hi;
  bool whole;
};

constexpr Limit RECIPE_LIMITS[] = {
  {"brewTemp", 10, 96, false},
  {"pressure", 3, 13, true},
  {"preinfusion", 0, 20, true},
  {"prePressure", 1, 9, true},
  {"bloom", 0, 20, true},
  {"targetWeight", 0, 300, false},
  {"weightOffset", 0, 20, false},
};
constexpr int RECIPE_FIELDS = sizeof(RECIPE_LIMITS) / sizeof(RECIPE_LIMITS[0]);

inline bool recipeValueOk(const Limit &l, float v) {
  if (!isfinite(v) || v < l.lo || v > l.hi) return false;
  return !l.whole || v == floorf(v);
}

inline const char *skipWs(const char *p, const char *end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
  return p;
}

// Where the value of the top-level key `key` starts in the JSON object [s, end), or
// nullptr. Keys are compared byte for byte, without unescaping.
inline const char *findTopKey(const char *s, const char *end, const char *key) {
  size_t klen = strlen(key);
  int depth = 0;
  for (const char *p = s; p < end; p++) {
    char c = *p;
    if (c == '{' || c == '[') depth++;
    else if (c == '}' || c == ']') depth--;
    else if (c == '"') {
      const char *start = ++p;
      while (p < end && *p != '"') p += *p == '\\' ? 2 : 1;
      if (p >= end) return nullptr;
      if (depth != 1) continue;
      const char *q = skipWs(p + 1, end);
      if (q < end && *q == ':' && (size_t)(p - start) == klen && !memcmp(start, key, klen))
        return skipWs(q + 1, end);
    }
  }
  return nullptr;
}

inline bool isNullValue(const char *p, const char *end) {
  return p && end - p >= 4 && !memcmp(p, "null", 4);
}

inline const char *number(const char *p, const char *end, double &v) {
  if (p >= end || !(*p == '-' || (*p >= '0' && *p <= '9'))) return nullptr;
  char *after;
  v = strtod(p, &after);
  if (after == p || after > end || !isfinite(v)) return nullptr;
  return after;
}

// Reads [[t s, bar], ...] at p into trace (anything with bool add(uint32_t t_ms, float bar)).
// Returns nullptr, or what is wrong.
template <typename Trace>
const char *parseTrace(const char *p, const char *end, Trace &trace) {
  static const char *MALFORMED = "manualTrace: expected [[s, bar], ...]";
  p = skipWs(p, end);
  if (p >= end || *p != '[') return MALFORMED;
  p = skipWs(p + 1, end);
  if (p < end && *p == ']') return "manualTrace is empty";
  for (;;) {
    double t, bar;
    if (p >= end || *p != '[') return MALFORMED;
    if (!(p = number(skipWs(p + 1, end), end, t))) return MALFORMED;
    p = skipWs(p, end);
    if (p >= end || *p != ',') return MALFORMED;
    if (!(p = number(skipWs(p + 1, end), end, bar))) return MALFORMED;
    p = skipWs(p, end);
    if (p >= end || *p != ']') return MALFORMED;
    if (t < 0 || t > 3600 || !trace.add((uint32_t)lround(t * 1000), (float)bar))
      return "manualTrace: times must increase, 0-9 bar, up to 1200 points";
    p = skipWs(p + 1, end);
    if (p < end && *p == ']') return nullptr;
    if (p >= end || *p != ',') return MALFORMED;
    p = skipWs(p + 1, end);
  }
}

}
