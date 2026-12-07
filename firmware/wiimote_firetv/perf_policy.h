#pragma once
#include <stdint.h>

namespace perf {
constexpr uint32_t idleMs=8000;
inline bool idleExpired(uint32_t now,uint32_t last){return uint32_t(now-last)>=idleMs;}
inline bool keepHandle(bool reuse,bool successful,bool complete,bool disconnected,bool sessionCache){
  return reuse&&successful&&complete&&(!disconnected||sessionCache);
}
// Only the connect stage on a known closed socket proves that no HTTP data
// was transmitted. Never infer this from a failed write or a stale socket.
inline bool unsentRefusal(bool wasOpen,bool connectError,bool refused,bool connected,bool headersSent){
  return !wasOpen&&connectError&&refused&&!connected&&!headersSent;
}
inline int32_t duration(uint32_t end,uint32_t start,bool available){
  return available?int32_t(uint32_t(end-start)):-1;
}
}
