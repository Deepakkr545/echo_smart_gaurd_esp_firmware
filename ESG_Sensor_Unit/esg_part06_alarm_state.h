#pragma once
#include <stdint.h>
namespace Esg06 {
inline bool due(uint32_t now, uint32_t deadline) {
  return deadline != 0 && uint32_t(now - deadline) < 0x80000000UL;
}
inline uint32_t deadline(uint32_t now, uint32_t delayMs) {
  const uint32_t value = now + delayMs;
  return value == 0 ? 1 : value;
}
struct Detection {
  uint8_t count = 0;
  bool latched = false, sustained = false, tracking = false;
  uint32_t since = 0;
  void reset() { count=0; latched=false; sustained=false; tracking=false; since=0; }
  // Invalid echoes are not confirmations or proof of departure. Retain
  // the episode latch until a valid out-of-zone reading or mode reset.
  bool sample(bool enabled, bool valid, bool inside, uint8_t required) {
    if (!enabled) { reset(); return false; }
    if (!valid) { count=0; tracking=false; return false; }
    if (!inside) { reset(); return false; }
    if (count < required) ++count;
    if (latched || count < required) return false;
    latched=true; return true;
  }
  bool sustainedTick(bool enabled, bool valid, bool inside, bool entryPending,
                     uint32_t now, uint32_t duration) {
    if (!enabled || !valid || !inside || !latched || entryPending) {
      tracking=false; return false;
    }
    if (sustained) return false;
    if (!tracking) { since=now; tracking=true; }
    if (uint32_t(now-since) < duration) return false;
    sustained=true; return true;
  }
};
struct FaultStreak {
  uint8_t kind=0; bool tracking=false, sent=false; uint32_t since=0;
  bool sample(uint8_t value, bool enabled, uint32_t now, uint32_t duration) {
    if (!enabled || value==0) { kind=0; tracking=false; sent=false; return false; }
    if (!tracking || kind!=value) { kind=value; tracking=true; sent=false; since=now; }
    if (sent || uint32_t(now-since)<duration) return false;
    sent=true; return true;
  }
};
inline uint32_t preserveDuration(uint32_t elapsed,uint32_t previous,uint32_t requested) {
  const uint32_t remaining=elapsed<previous?previous-elapsed:0;
  return remaining>requested?remaining:requested;
}
}
