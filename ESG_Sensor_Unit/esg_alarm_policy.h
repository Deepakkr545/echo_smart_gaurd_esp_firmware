#pragma once

// esg_part06_alarm_state.h (consolidated)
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
  uint8_t invalidStreak = 0;
  bool latched = false, sustained = false, tracking = false;
  uint32_t since = 0;
  void reset() { count=0; invalidStreak=0; latched=false; sustained=false; tracking=false; since=0; }
  // Tolerate 1 transient missed echo without clearing streak; reset on 2+
  // consecutive invalid readings or any valid out-of-zone reading.
  bool sample(bool enabled, bool valid, bool inside, uint8_t required) {
    if (!enabled) { reset(); return false; }
    if (!valid) { if (++invalidStreak >= 2) { count=0; tracking=false; } return false; }
    invalidStreak = 0;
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

// esg_part15_policy.h (consolidated)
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
