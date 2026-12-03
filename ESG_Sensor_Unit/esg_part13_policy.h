#pragma once
#include <stdint.h>
#include <stddef.h>
namespace Esg13 {
inline uint32_t remaining(uint32_t now,uint32_t start,uint32_t duration) {
  const uint32_t elapsed=now-start;
  return elapsed<duration?duration-elapsed:0;
}
inline bool validDuration(uint32_t duration) {return duration>0 && duration<=300000UL;}
inline bool directPair(size_t peers,size_t pins) {return peers==1 && pins==1;}
}
