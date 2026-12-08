#pragma once
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <string.h>

namespace remote {
// Status LED flashes while waiting for IPv4, without blocking either task.
constexpr uint32_t wifiLedHalfPeriodMs=250;
inline bool wifiLedOn(bool connected,uint32_t uptime){
  return !connected&&((uptime/wifiLedHalfPeriodMs)%2u==0);
}
// SNTP accepts a DNS hostname or IPv4 address, not a URL or host:port.
constexpr size_t ntpHostCapacity=128;
inline bool validNtpHost(const char* host){
  if(!host||!*host)return false;
  size_t len=strlen(host);
  if(len>=ntpHostCapacity)return false;
  bool numeric=true;
  size_t label=0;
  for(size_t i=0;i<len;++i){
    char c=host[i];
    bool digit=c>='0'&&c<='9';
    bool alpha=(c>='a'&&c<='z')||(c>='A'&&c<='Z');
    if(c=='.'){
      if(!label||host[i-1]=='-')return false;
      label=0;
    }else{
      if(!(digit||alpha||c=='-')||(!label&&c=='-')||++label>63)return false;
      if(!digit)numeric=false;
    }
  }
  if(!label||host[len-1]=='-')return false;
  if(numeric){
    unsigned parts=0,value=0,digits=0;
    for(size_t i=0;i<=len;++i){
      char c=host[i];
      if(c=='.'||c==0){
        if(!digits||value>255||++parts>4)return false;
        value=0;digits=0;
      }else{
        if(++digits>3)return false;
        value=value*10+unsigned(c-'0');
      }
    }
    return parts==4;
  }
  return true;
}
// The secondary is absent unless the user explicitly configures it.
inline const char* secondaryNtpHost(const char* secondary){
  return validNtpHost(secondary)?secondary:nullptr;
}
struct Key { uint32_t mask; const char* name; const char* path; bool repeat; bool nativeHold; };
// ESP32Wiimote ButtonState masks; vertical controller orientation.
constexpr Key keys[] = {
  {0x0008,"A","/v1/FireTV?action=select",false,false},
  {0x0004,"B","/v1/FireTV?action=back",false,false},
  {0x0002,"ONE","/v1/media?action=play",false,false},
  {0x0001,"TWO","/v1/FireTV?action=menu",false,false},
  {0x1000,"PLUS","/v1/FireTV?action=volume_up",true,false},
  {0x0010,"MINUS","/v1/FireTV?action=volume_down",true,false},
  {0x0080,"HOME","/v1/FireTV?action=home",false,false},
  {0x0800,"UP","/v1/FireTV?action=dpad_up",true,true},
  {0x0400,"DOWN","/v1/FireTV?action=dpad_down",true,true},
  {0x0100,"LEFT","/v1/FireTV?action=dpad_left",true,true},
  {0x0200,"RIGHT","/v1/FireTV?action=dpad_right",true,true},
};
constexpr size_t count = sizeof(keys)/sizeof(keys[0]);
// Decide the mode once for each new press. A later mode change must not
// cancel the release obligation of a previously transmitted native keyDown.
inline bool nativeHoldForKey(bool enabled,int key){
  return enabled&&key>=0&&size_t(key)<count&&keys[key].nativeHold;
}
constexpr uint32_t maxAge = 500, initialDelay = 400, repeatDelay = 220, maxHold = 5000;
inline bool elapsed(uint32_t now,uint32_t since,uint32_t interval){return uint32_t(now-since)>=interval;}
struct Edges {
  uint32_t previous=0,suppressed=0;
  void reset(uint32_t bits){previous=bits;suppressed=bits;}
  uint32_t update(uint32_t bits){uint32_t changed=(previous^bits)&~suppressed;suppressed&=bits;previous=bits;return changed;}
};
inline bool repeatAllowed(int key,uint32_t mask,uint32_t now,uint32_t start){return key>=0 && size_t(key)<count && keys[key].repeat && (mask&keys[key].mask) && !elapsed(now,start,maxHold);}
enum class PortState { Open, Refused, Reset, Unavailable };
inline PortState classifyPort(int error){
  if(error==0)return PortState::Open;
  if(error==ECONNREFUSED)return PortState::Refused;
  if(error==ECONNRESET)return PortState::Reset;
  return PortState::Unavailable;
}
inline bool mayActivate(bool explicitPress,PortState state){
  return explicitPress&&(state==PortState::Refused||state==PortState::Reset);
}
// A DIAL POST can start Lightning even if the response is truncated.
// Never resend it automatically. Check the service after any uncertain delivery.
enum class DialOutcome { NotAttempted, Accepted, Uncertain, Rejected };
inline DialOutcome dialOutcome(bool attempted,bool complete,int status){
  if(!attempted)return DialOutcome::NotAttempted;
  if(!complete)return DialOutcome::Uncertain;
  return status>=200&&status<300?DialOutcome::Accepted:DialOutcome::Rejected;
}
inline bool shouldCheckLightning(DialOutcome result){
  return result==DialOutcome::Accepted||result==DialOutcome::Uncertain;
}
constexpr int dialProbeAttempts=6;
constexpr uint32_t dialProbeIntervalMs=200;
inline bool freshDemand(uint32_t now,uint32_t at,uint32_t generation,uint32_t current){
  return generation==current&&!elapsed(now,at,maxAge);
}
// Only a fresh, explicitly captured press can survive a bounded pre-send recovery.
// Taking it consumes it before the first POST, regardless of that POST's outcome.
constexpr uint32_t recoveryMaxAge=4000;
// A captured, unsent key is retained during a cold handshake or a short retry
// delay, but never across Bluetooth generations or beyond its bounded age.
inline bool pendingDemand(bool connected,uint32_t serial,uint32_t consumed,
                          uint32_t now,uint32_t at,uint32_t generation,uint32_t current){
  return connected&&serial!=consumed&&generation==current&&!elapsed(now,at,recoveryMaxAge);
}
// Physical recovery has its own short throttle. Background failures must not
// consume a demand or force the user to wait through their exponential backoff.
struct DemandThrottle {
  uint32_t last=0;
  bool active=false;
  bool ready(uint32_t now) const {return !active||elapsed(now,last,1000);}
  void failed(uint32_t now){last=now;active=true;}
  void succeeded(){active=false;}
};
struct RecoveryPress {
  uint32_t at, generation, serial;
  int key;
  bool pending=true;
  bool take(uint32_t now,uint32_t currentGeneration,uint32_t currentSerial,bool connected,bool validated){
    if(!pending)return false;
    pending=false;
    return connected&&validated&&key>=0&&size_t(key)<count&&
      generation==currentGeneration&&serial==currentSerial&&!elapsed(now,at,recoveryMaxAge);
  }
};
// Attempts are spaced after completion, with rollover-safe elapsed arithmetic.
struct RecoveryBackoff {
  uint32_t last=0, wait=0;
  bool ready(uint32_t now) const {return !wait||elapsed(now,last,wait);}
  void failed(uint32_t now){last=now;wait=wait?(wait<15000?wait*2:30000):1000;}
  void succeeded(){wait=0;}
};

}
