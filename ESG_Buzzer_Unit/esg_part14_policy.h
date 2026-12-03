#pragma once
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
