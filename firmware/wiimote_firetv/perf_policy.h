#pragma once
#include <stdint.h>
#include <string.h>

namespace perf {
constexpr uint32_t defaultIdleMs=0, comparisonIdleMs=8000, heartbeatMs=1000;
constexpr bool defaultHeartbeat=true;
// ESP-IDF treats nullptr as a request to delete Content-Type and may return
// ESP_ERR_NOT_FOUND on a fresh GET. Always use a non-null empty payload.
struct Payload {const char* data; int size;};
inline Payload payload(bool get,const char* body){
  const char* data=(!get&&body)?body:"";
  return {data,int(strlen(data))};
}
inline bool idleExpired(uint32_t now,uint32_t last,uint32_t limit){
  return limit!=0&&uint32_t(now-last)>=limit;
}
inline bool heartbeatDue(bool enabled,bool reuse,bool connected,bool ready,bool socketOpen,
                         bool busy,uint32_t now,uint32_t last){
  return enabled&&reuse&&connected&&ready&&socketOpen&&!busy&&uint32_t(now-last)>=heartbeatMs;
}
// A missing socket may be warmed with a read-only status request, never DIAL.
inline bool warmDue(bool enabled,bool reuse,bool connected,bool socketOpen,
                    bool busy,bool backoffReady){
  return enabled&&reuse&&connected&&!socketOpen&&!busy&&backoffReady;
}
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
