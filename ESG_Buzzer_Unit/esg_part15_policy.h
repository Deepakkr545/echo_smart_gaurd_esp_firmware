#pragma once
#include <stdint.h>
namespace Esg15 {
inline bool usableTrigger(float cm) { return cm >= 20.1f && cm <= 450.0f; }
inline bool unsignedField(const char* s, unsigned max, unsigned& value) {
  if (!s || !*s) return false;
  unsigned n=0;
  for (; *s; ++s) {
    if (*s<'0' || *s>'9') return false;
    unsigned d=unsigned(*s-'0');
    if (d>max || n>(max-d)/10U) return false;
    n=n*10U+d;
  }
  value=n; return true;
}
inline bool distanceField(const char* s, float& value) {
  if(!s || !*s) return false;
  unsigned whole=0, tenth=0; bool digit=false;
  while(*s>='0' && *s<='9') {
    digit=true; unsigned d=unsigned(*s++-'0');
    if(whole>(450U-d)/10U)return false;
    whole=whole*10U+d;
  }
  if(!digit)return false;
  if(*s=='.') { ++s; if(*s<'0'||*s>'9')return false; tenth=unsigned(*s++-'0'); }
  if(*s)return false;
  float cm=whole+tenth/10.0f;
  if(!usableTrigger(cm))return false;
  value=cm;return true;
}
inline bool fresh(bool seen,uint32_t now,uint32_t last,uint32_t limit){return seen && uint32_t(now-last)<limit;}
inline bool retryable(bool attempted,unsigned attempts,uint32_t now,uint32_t start){return !attempted && attempts<3 && uint32_t(now-start)<30000U;}
}
