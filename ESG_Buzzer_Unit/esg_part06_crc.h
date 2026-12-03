#pragma once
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
