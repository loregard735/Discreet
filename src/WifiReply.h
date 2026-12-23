#pragma once

namespace comm {

struct WifiReply {
  int status;
  long offInS;
};

inline WifiReply wifiReply(bool viaBle, bool on, bool bluetoothOnly, long reopenS) {
  if (!viaBle) return {403, 0};
  if (!on) return {400, 0};
  if (!bluetoothOnly) return {200, -1};
  return {200, reopenS};
}

}
