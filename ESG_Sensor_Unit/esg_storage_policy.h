#pragma once

// esg_part06_crc.h (consolidated)
#include <stdint.h>
#include <stddef.h>
namespace Esg06 {
inline uint32_t journalCrc32(const void *data,size_t size,uint32_t crc=0xffffffffUL) {
  const uint8_t *p=static_cast<const uint8_t*>(data);
  while(size--) { crc^=*p++; for(unsigned i=0;i<8;++i)crc=(crc>>1)^(0xedb88320UL & (0U-(crc&1U))); }
  return crc;
}
inline bool newerGeneration(uint32_t a,uint32_t b){return a!=b && uint32_t(a-b)<0x80000000UL;}
}

// esg_part06_legacy.h (consolidated)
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
