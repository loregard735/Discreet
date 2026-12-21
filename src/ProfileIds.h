#pragma once
// Profile ids: 8 lowercase hex characters, made by the profile editor (or by the
// migration from /profiles.json). Each profile is the file /profiles/<id>.json.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace profstore {

static const size_t ID_LEN = 8;

static bool validId(const char *s) {
  if (!s) return false;
  for (size_t i = 0; i < ID_LEN; i++) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return s[ID_LEN] == '\0';
}

static void formatId(uint32_t v, char out[ID_LEN + 1]) { snprintf(out, ID_LEN + 1, "%08lx", (unsigned long)v); }

// "/profiles/<id>.json" or "<id>.json" -> id. False for any other file.
static bool idFromFileName(const char *name, char out[ID_LEN + 1]) {
  if (!name) return false;
  const char *slash = strrchr(name, '/');
  const char *base = slash ? slash + 1 : name;
  if (strlen(base) != ID_LEN + 5 || strcmp(base + ID_LEN, ".json")) return false;
  memcpy(out, base, ID_LEN);
  out[ID_LEN] = '\0';
  return validId(out);
}

}  // namespace profstore
