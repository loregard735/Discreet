#pragma once

// config.json is replaced by writing config.tmp, removing config.json, then renaming.
// A failed rename leaves config.tmp as the only copy; these decide what to read and fix.
namespace cfgfile {

enum Source { NONE, MAIN, TMP };

inline Source readFrom(bool mainExists, bool tmpExists) {
  return mainExists ? MAIN : tmpExists ? TMP : NONE;
}

struct BootPlan {
  Source read;
  bool restoreTmp;
  bool removeTmp;
  bool keepBadMain;
};

inline BootPlan bootPlan(bool mainExists, bool mainParses, bool tmpExists, bool tmpParses) {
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
