#pragma once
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
