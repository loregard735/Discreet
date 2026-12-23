#pragma once

// config.json is replaced by writing config.tmp, removing config.json, then renaming.
// A failed rename leaves config.tmp as the only copy; these decide what to read and fix.
namespace cfgfile {

enum Source { NONE, MAIN, TMP };

inline Source readFrom(bool mainExists, bool tmpExists) {
  return mainExists ? MAIN : tmpExists ? TMP : NONE;
}

// "Missing" must be certain: an SD card that does not answer also fails every lookup.
enum FileState { PRESENT, MISSING, SD_UNSURE };

inline FileState fileState(bool statOk, bool statSaysNoSuchFile, bool rootOpens) {
  if (statOk) return PRESENT;
  return statSaysNoSuchFile && rootOpens ? MISSING : SD_UNSURE;
}

enum SsidCheck { SSID_OK, SSID_EMPTY, SSID_WOULD_BE_LOST };

inline SsidCheck checkSsid(FileState config, bool stored, bool inUse, bool posted, bool postedEmpty) {
  if (posted && !postedEmpty) return SSID_OK;
  if (config == MISSING) return inUse ? SSID_WOULD_BE_LOST : SSID_OK;
  return posted && stored ? SSID_EMPTY : SSID_OK;
}

struct BootPlan {
  Source read;
  bool restoreTmp;
  bool removeTmp;
  bool keepBadMain;
};

// TOO_BIG: well-formed for all we know, it just did not fit in memory; no file is touched.
enum MainState { MAIN_MISSING, MAIN_PARSES, MAIN_DAMAGED, MAIN_TOO_BIG };

inline BootPlan bootPlan(MainState main, bool tmpExists, bool tmpParses) {
  if (main == MAIN_TOO_BIG) return BootPlan{tmpParses ? TMP : NONE, false, false, false};
  bool mainExists = main != MAIN_MISSING, mainParses = main == MAIN_PARSES;
  BootPlan p{readFrom(mainExists, tmpExists), false, false, false};
  if (p.read == MAIN && !mainParses && tmpExists && tmpParses) {
    p.read = TMP;
    p.keepBadMain = true;
  }
  if (p.read == MAIN) p.removeTmp = tmpExists && mainParses;
  if (p.read == TMP) p.restoreTmp = tmpParses;
  return p;
}

}  // namespace cfgfile
