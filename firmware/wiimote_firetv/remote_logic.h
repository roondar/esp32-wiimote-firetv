#pragma once
#include <stdint.h>
#include <stddef.h>

namespace remote {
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
constexpr uint32_t maxAge = 500, initialDelay = 400, repeatDelay = 220, maxHold = 5000;
inline bool elapsed(uint32_t now,uint32_t since,uint32_t interval){return uint32_t(now-since)>=interval;}
struct Edges {
  uint32_t previous=0,suppressed=0;
  void reset(uint32_t bits){previous=bits;suppressed=bits;}
  uint32_t update(uint32_t bits){uint32_t changed=(previous^bits)&~suppressed;suppressed&=bits;previous=bits;return changed;}
};
inline bool repeatAllowed(int key,uint32_t mask,uint32_t now,uint32_t start){return key>=0 && size_t(key)<count && keys[key].repeat && (mask&keys[key].mask) && !elapsed(now,start,maxHold);}
}
