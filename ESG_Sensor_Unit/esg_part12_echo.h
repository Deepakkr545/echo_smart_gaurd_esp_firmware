#pragma once
#include <stdint.h>
// ISR-facing functions are forced inline: no heap, no I/O, no blocking.
namespace Esg12 {
struct EchoCapture {
  volatile uint8_t phase=0; // idle, wait rise, wait fall, complete
  volatile uint32_t started=0, rise=0, ended=0, width=0;
  inline void reset() { phase=0; width=0; }
  inline void begin(uint32_t now) { started=now; width=0; phase=1; }
  __attribute__((always_inline)) inline void edge(uint32_t now,bool high,uint32_t timeout) {
    if (phase==1 && high && uint32_t(now-started)<timeout) { rise=now; phase=2; }
    else if (phase==2 && !high) {
      width=uint32_t(now-rise); ended=now;
      if (uint32_t(now-started)>=timeout || width==0) width=0;
      phase=3;
    }
  }
  // Caller owns interrupt exclusion. Never pass a stale echo as current.
  inline bool take(uint32_t now,uint32_t timeout,uint32_t stale,uint32_t &out) {
    if(phase==0) return false;
    if(phase==3) { out=uint32_t(now-ended)>stale?0:width; reset(); return true; }
    if(uint32_t(now-started)>=timeout) { out=0;reset();return true; }
    return false;
  }
};
}
