#pragma once
#include <stdint.h>
namespace Esg12 {
// All times are micros(), modulo 2^32. A command may extend the deadline
// only by a bounded interval from now, never by an accumulated lifetime.
struct PatternClock {
  volatile bool active=false, muted=false, high=false;
  volatile uint8_t pattern=1, step=0;
  volatile uint32_t deadline=0, nextEdge=0;
  __attribute__((always_inline)) static inline bool due(uint32_t now,uint32_t at) { return int32_t(now-at)>=0; }
  __attribute__((always_inline)) static inline uint32_t span(uint8_t p,uint8_t i) {
    if(p==2) return 600000U;
    if(p==3) return 120000U;
    if(p==4) return i==3?600000U:150000U;
    return 0;
  }
  inline void start(uint32_t now,uint8_t p,uint32_t ms,bool mute) {
    pattern=p>=1 && p<=4?p:1; step=0; muted=mute;
    const uint32_t bounded=ms>300000U?300000U:ms;
    deadline=now+bounded*1000U; nextEdge=now+span(pattern,0); active=bounded!=0; high=active&&!muted;
  }
  inline void stop() { active=false; high=false; }
  inline void extend(uint32_t now,uint32_t ms) {
    if(!active || due(now,deadline)) return;
    const uint32_t bounded=ms>300000U?300000U:ms;
    const uint32_t target=now+bounded*1000U;
    if(int32_t(target-deadline)>0) deadline=target;
  }
  __attribute__((always_inline)) inline bool tick(uint32_t now) {
    if(!active || due(now,deadline)) { active=false; high=false; return false; }
    // Do not replay missed edges if interrupts were masked. Limit ISR work to
    // one transition and reset the step deadline. Absolute cutoff is retained.
    if(pattern!=1 && due(now,nextEdge)) {
      const uint8_t limit=pattern==4?4:2;
      step=uint8_t(step+1);if(step>=limit)step=0;
      nextEdge=now+span(pattern,step);
    }
    high=!muted && (step&1U)==0;return high;
  }
};
}
