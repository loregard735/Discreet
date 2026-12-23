#pragma once

namespace comm {

struct WifiReply {
  int status;
  long offInS;
};

inline WifiReply wifiReply(bool viaBle, bool on, bool windowOnly, long windowS) {
  if (!viaBle) return {403, 0};
  if (!on) return {400, 0};
  if (!windowOnly) return {200, -1};
  return {200, windowS};
}

}
