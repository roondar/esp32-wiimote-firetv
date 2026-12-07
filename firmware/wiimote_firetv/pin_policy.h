#pragma once
#include <stddef.h>
#include <stdint.h>

namespace pin {
constexpr size_t digestSize=32;
inline bool equalDigest(const uint8_t* expected,const uint8_t* actual){
  if(!expected||!actual)return false;
  uint8_t diff=0;
  for(size_t i=0;i<digestSize;++i)diff|=expected[i]^actual[i];
  return diff==0;
}
// The exact terminal certificate is the trust anchor, not the presented CA.
// Only the missing PKI trust-anchor flag may be waived; keep all other checks.
inline bool accept(int depth,bool pinMatches,uint32_t flags,uint32_t untrustedFlag){
  return depth>=0&&(depth!=0||pinMatches)&&(flags&~untrustedFlag)==0;
}
}
