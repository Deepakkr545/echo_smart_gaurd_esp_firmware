#pragma once
#include <stdint.h>

// When the private link between Sensor and Buzzer starts and ends.
namespace Esg14Policy {
constexpr uint32_t outageMs = 8000UL, directRetryMs = 7000UL, probeWindowMs = 8000UL, stableMs = 15000UL;
inline bool elapsed(uint32_t now, uint32_t then, uint32_t duration) { return uint32_t(now - then) >= duration; }
struct Loss {
  bool observing = false; uint32_t since = 0;
  bool due(uint32_t now, bool lease) {
    if (lease) { observing = false; return false; }
    if (!observing) { observing = true; since = now; return false; }
    return elapsed(now, since, outageMs);
  }
};
// What the Buzzer says about the router while a Sensor is on its private link.
// Buzzers before 1.5.4 say nothing.
enum class PeerRouter : uint8_t { Unknown, Away, Back };
// The Sensor has one radio: joining the router breaks the private link for some
// seconds. While that link works it goes only when the Buzzer is on the router.
inline bool probeAllowed(bool linked, bool safe, PeerRouter peer, uint8_t failures, uint32_t sinceProbe) {
  if (!linked) return sinceProbe >= 15000UL;
  if (!safe || peer == PeerRouter::Away) return false;
  if (peer == PeerRouter::Unknown) return sinceProbe >= 300000UL;
  return !failures || sinceProbe >= (10000UL << (failures < 5 ? failures : 5));
}
// The Buzzer's search for the router. Every second look is on the channel the
// router used last; the others go through all channels, the usual ones first.
struct Search {
  static constexpr uint32_t LookMs = 2500UL, JoinMs = 10000UL;
  uint8_t channel = 0, turn = 0, failures = 0;
  bool joining = false;
  uint32_t lookedAt = 0, joinAt = 0;
  void restart(uint32_t now) { turn = failures = 0; joining = false; lookedAt = now; }
  void joined() { joining = false; failures = 0; }
  bool mayLook(uint32_t now) const { return !joining && elapsed(now, lookedAt, LookMs); }
  uint8_t look(uint32_t now) {
    static const uint8_t order[13] = {1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13};
    lookedAt = now;
    const uint8_t n = turn++;
    if (turn >= 26) turn = 0;
    return channel && !(n & 1) ? channel : order[(channel ? n / 2 : n) % 13];
  }
  bool mayJoin(uint32_t now) const { return !failures || elapsed(now, joinAt, 10000UL << (failures < 5 ? failures : 5)); }
  void join(uint32_t now) { joining = true; joinAt = now; }
  // True once when a try took too long.
  bool joinFailed(uint32_t now) {
    if (!joining || !elapsed(now, joinAt, JoinMs)) return false;
    joining = false; if (failures < 255) ++failures;
    return true;
  }
};
inline bool canDropAP(bool stable, bool busy, unsigned clients) {
  return stable && !busy && clients == 0;
}
} // namespace Esg14Policy
