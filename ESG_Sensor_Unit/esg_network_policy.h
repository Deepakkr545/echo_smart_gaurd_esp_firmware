#pragma once

// esg_part07_policy.h (consolidated)
#include <stdint.h>
namespace Esg07 {
inline uint32_t elapsed(uint32_t now, uint32_t then) { return now-then; }
inline bool retryDue(uint32_t now, uint32_t attempted, bool associated,
                     uint32_t associatedAt, bool dhcpFailed, bool scanning,
                     uint32_t scanAt) {
  if (scanning && elapsed(now,scanAt)<15000UL) return false;
  if (associated && !dhcpFailed && elapsed(now,associatedAt)<60000UL) return false;
  return elapsed(now,attempted)>=30000UL;
}
inline bool onLink(uint32_t source,uint32_t own,uint32_t mask) {
  if (!mask || mask==0xffffffffUL || !own || !source || source==own) return false;
  const uint32_t host=source&~mask;
  return (source&mask)==(own&mask) && host!=0 && host!=~mask;
}
inline bool replyWindow(bool active,bool accepted,uint32_t now,uint32_t issued) {
  return active && !accepted && elapsed(now,issued)<4500UL;
}
inline bool cacheFresh(bool valid,uint32_t now,uint32_t learned) {
  return valid && elapsed(now,learned)<15000UL;
}
}

// esg_part13_policy.h (consolidated)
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

// esg_part14_policy.h (consolidated)
#include <stdint.h>
namespace Esg14Policy {
constexpr uint32_t outageMs=8000UL, directRetryMs=12000UL, routerProbeMs=60000UL, probeWindowMs=12000UL, stableMs=15000UL;
inline bool elapsed(uint32_t now,uint32_t then,uint32_t duration){return uint32_t(now-then)>=duration;}
struct Loss {
  bool observing=false; uint32_t since=0;
  bool due(uint32_t now,bool lease){if(lease){observing=false;return false;} if(!observing){observing=true;since=now;return false;}return elapsed(now,since,outageMs);}
};
inline bool probeAllowed(bool directLinked,bool safe,uint32_t now,uint32_t since){return (!directLinked || safe) && elapsed(now,since,routerProbeMs);}
inline bool stationRequest(bool direct,bool lease,bool stationMatch,bool apMatch){return !direct || (lease && stationMatch && !apMatch);}
inline bool canDropAP(bool stable,bool busy,unsigned clients){return stable && !busy && clients==0;}
}
