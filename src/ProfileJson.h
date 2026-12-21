#pragma once

#include <stdio.h>
#include <string.h>
#include <math.h>
#include "ProfileEngine.h"

namespace prof {

static const char *const CONTROL_NAMES[5] = {"pressure", "flow", "power", "pause", "end"};
static const char *const CURVE_NAMES[4] = {"flat", "linear", "ease", "bell"};
static const char *const AXIS_NAMES[2] = {"time", "weight"};
static const char *const EXIT_NAMES[EX_COUNT] = {"phaseTime", "shotTime", "weight", "weightPct", "pressure", "flow", "temp"};

static bool keptInName(unsigned char c) {
  return c >= 0x80 || (c >= ' ' && c != '"' && c != '\\');
}

static size_t dropPartialUtf8Tail(const char *s, size_t k) {
  size_t lead = k;
  while (lead && ((unsigned char)s[lead - 1] & 0xC0) == 0x80) lead--;
  if (!lead) return k;
  unsigned char c = s[lead - 1];
  size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
  return k - (lead - 1) < need ? lead - 1 : k;
}

static void copyName(char *dst, const char *src) {
  size_t k = 0;
  for (const char *p = src ? src : ""; *p && k + 1 < (size_t)NAME_LEN; p++)
    if (keptInName(*p)) dst[k++] = *p;
  dst[dropPartialUtf8Tail(dst, k)] = '\0';
}

namespace json_detail {

struct Out {
  char *buf;
  size_t n, len;
  bool ok;

  void put(const char *s, size_t k) {
    if (!ok) return;
    if (len + k + 1 > n) { ok = false; return; }
    memcpy(buf + len, s, k);
    len += k;
    buf[len] = '\0';
  }
  void str(const char *s) { put(s, strlen(s)); }
  void quoted(const char *s) {
    put("\"", 1);
    for (; *s; s++) {
      if (*s == '"' || *s == '\\') put("\\", 1);
      put(s, 1);
    }
    put("\"", 1);
  }
  void num(float v) {
    if (!isfinite(v)) { str("null"); return; }
    char t[24];
    int k = snprintf(t, sizeof(t), "%.2f", v);
    if (strchr(t, '.')) {
      while (t[k - 1] == '0') t[--k] = '\0';
      if (t[k - 1] == '.') t[--k] = '\0';
    }
    if (!strcmp(t, "-0")) strcpy(t, "0");
    str(t);
  }
  void key(const char *k) { quoted(k); put(":", 1); }
};

}

// Returns the length written, or 0 if it did not fit. A null id leaves the key out.
static size_t writeJson(const Profile &p, const char *id, char *buf, size_t n) {
  json_detail::Out o{buf, n, 0, true};
  if (n) buf[0] = '\0';
  o.str("{");
  if (id) { o.key("id"); o.quoted(id); o.str(","); }
  o.key("name"); o.quoted(p.name);
  o.str(","); o.key("targetWeight"); o.num(p.targetWeight);
  o.str(","); o.key("phases"); o.str("[");
  for (int i = 0; i < p.nPhases; i++) {
    const Phase &f = p.phases[i];
    if (i) o.str(",");
    o.str("{");
    o.key("name"); o.quoted(f.name);
    o.str(","); o.key("control"); o.quoted(CONTROL_NAMES[f.control < 5 ? f.control : 0]);
    o.str(","); o.key("curve"); o.quoted(CURVE_NAMES[f.curve < 4 ? f.curve : 0]);
    o.str(","); o.key("axis"); o.quoted(AXIS_NAMES[f.axis < 2 ? f.axis : 0]);
    o.str(","); o.key("from"); o.num(f.from);
    o.str(","); o.key("to"); o.num(f.to);
    o.str(","); o.key("limit"); o.num(f.limit);
    o.str(","); o.key("exits"); o.str("[");
    for (int k = 0; k < f.nExits; k++) {
      const Exit &e = f.exits[k];
      if (k) o.str(",");
      o.str("{"); o.key("type"); o.quoted(EXIT_NAMES[e.kind < EX_COUNT ? e.kind : 0]);
      o.str(","); o.key("op"); o.quoted(e.below ? "<=" : ">=");
      o.str(","); o.key("value"); o.num(e.value);
      o.str("}");
    }
    o.str("]}");
  }
  o.str("]}");
  if (!o.ok) { if (n) buf[0] = '\0'; return 0; }
  return o.len;
}

}
