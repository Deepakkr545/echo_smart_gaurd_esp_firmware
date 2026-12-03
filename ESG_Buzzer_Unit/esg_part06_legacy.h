#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
namespace Esg06 {
template<size_t N> inline bool legacyText(const char (&v)[N]) { return memchr(v,0,N)!=nullptr; }
template<size_t N,size_t M> inline bool legacyText(const char (&v)[N][M]) {
  for(size_t i=0;i<N;++i) if(!legacyText(v[i])) return false;
  return true;
}
inline bool legacyFlag(const bool &v) { return *reinterpret_cast<const uint8_t*>(&v)<=1; }
inline bool legacyMagic(const char (&v)[4],const char *expected) {
  return expected && strlen(expected)==4 && memcmp(v,expected,4)==0;
}
inline bool legacyDistance(float v) {return isfinite(v) && v>=0.0f && v<=450.0f;}
inline bool legacyMode(const char *v) {return strcmp(v,"off")==0 || strcmp(v,"home")==0 || strcmp(v,"red_alert")==0 || strcmp(v,"test")==0;}
}
