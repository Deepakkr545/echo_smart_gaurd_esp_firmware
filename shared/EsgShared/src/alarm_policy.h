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
// Where a reading lies. Between the trigger line and the release line nothing
// changes, so an object standing on the line cannot set off repeated alarms.
enum class Zone : uint8_t { Invalid, Clear, Edge, Inside };
inline Zone zoneFor(float cm, float triggerCm, float releaseCm) {
  return !(cm > 0) ? Zone::Invalid : cm < triggerCm ? Zone::Inside : cm < releaseCm ? Zone::Edge : Zone::Clear;
}
// Works on single pings, so it decides as soon as enough of them agree instead
// of waiting for whole groups of three. `agreeing` pings in a row that measure
// nearly the same distance are enough (0 = not used); otherwise `required` pings
// are. A quick ping follows sooner than the normal pace and counts only when it
// agrees.
struct Detection {
  static constexpr uint8_t ClearPings = 7;      // this many free pings end an intrusion, about 0.4 s
  static constexpr float AgreeCm = 15.0f;
  static constexpr uint8_t InvalidHold = 6;   // pings without an echo, about 0.36 s
  uint8_t count = 0, agree = 0, invalidStreak = 0, clearStreak = 0;
  float low = 0, high = 0;
  bool latched = false, sustained = false, tracking = false;
  uint32_t since = 0;
  void reset() { *this = Detection(); }
  // True once per new intrusion.
  bool sample(bool enabled, Zone zone, uint8_t required, float cm = 0, uint8_t agreeing = 0, bool quick = false) {
    if (!enabled) { reset(); return false; }
    // A missing echo keeps what was counted for a while: a person far away often
    // returns an echo only every second or third ping. A longer gap starts over.
    if (zone == Zone::Invalid) { if (++invalidStreak >= InvalidHold) { invalidStreak = InvalidHold; count = agree = 0; tracking = false; } return false; }
    invalidStreak = 0;
    if (zone == Zone::Clear) {
      if (count) --count; // one stray echo must not hide a person
      if (agree) --agree;
      if (++clearStreak >= ClearPings) reset();
      return false;
    }
    clearStreak = 0;
    if (zone == Zone::Edge) return false;
    const float l = cm < low ? cm : low, h = cm > high ? cm : high;
    if (!agree || h - l > AgreeCm) { agree = 0; low = high = cm; } else { low = l; high = h; }
    if (agree < 255) ++agree;
    if (!quick && count < required) ++count;
    if (latched || (count < required && !(agreeing && agree >= agreeing))) return false;
    latched = true; return true;
  }
  bool sustainedTick(bool enabled, Zone zone, bool entryPending, uint32_t now, uint32_t duration) {
    const bool present = zone == Zone::Inside || (zone == Zone::Edge && latched);
    if (!enabled || !present || !latched || entryPending) { tracking = false; return false; }
    if (sustained) return false;
    if (!tracking) { since = now; tracking = true; }
    if (uint32_t(now - since) < duration) return false;
    sustained = true; return true;
  }
};
struct FaultStreak {
  uint8_t kind = 0; bool tracking = false, sent = false; uint32_t since = 0;
  bool sample(uint8_t value, bool enabled, uint32_t now, uint32_t duration) {
    if (!enabled || value == 0) { kind = 0; tracking = false; sent = false; return false; }
    if (!tracking || kind != value) { kind = value; tracking = true; sent = false; since = now; }
    if (sent || uint32_t(now - since) < duration) return false;
    sent = true; return true;
  }
};
inline uint32_t preserveDuration(uint32_t elapsed, uint32_t previous, uint32_t requested) {
  const uint32_t remaining = elapsed < previous ? previous - elapsed : 0;
  return remaining > requested ? remaining : requested;
}
} // namespace Esg06

namespace Esg15 {
inline bool usableTrigger(float cm) { return cm >= 20.1f && cm <= 450.0f; }
// What the night schedule has to do now. A Sensor without a usable trigger
// distance is never armed, because it could not detect anything. It is armed
// as soon as a calibration succeeds during the night.
enum class NightStep : uint8_t { None, Arm, Disarm, NotCalibrated };
inline NightStep nightStep(bool night, bool armed, bool armedByNight, bool ownerDisarmed, bool calibrating, float triggerCm) {
  if (!night) return armedByNight ? NightStep::Disarm : NightStep::None;
  if (armed || ownerDisarmed || calibrating) return NightStep::None;
  return usableTrigger(triggerCm) ? NightStep::Arm : NightStep::NotCalibrated;
}
// Sound travels faster in warm air. A wall at 3 m reads about 15 cm closer
// when the air is 30 C warmer than at calibration, so the margin grows with distance.
inline float safetyMargin(float wallCm) { const float m = wallCm * 0.055f; return m > 15.0f ? m : 15.0f; }
inline float releaseDistance(float triggerCm, float wallCm) {
  // Without a wall (open area) the line has a fixed 10 cm band.
  const float gap = wallCm > triggerCm ? (wallCm - triggerCm) * 0.4f : 10.0f;
  return triggerCm + (gap > 10.0f ? 10.0f : gap < 1.0f ? 1.0f : gap);
}
inline bool unsignedField(const char *s, unsigned max, unsigned &value) {
  if (!s || !*s) return false;
  unsigned n = 0;
  for (; *s; ++s) {
    if (*s < '0' || *s > '9') return false;
    unsigned d = unsigned(*s - '0');
    if (d > max || n > (max - d) / 10U) return false;
    n = n * 10U + d;
  }
  value = n; return true;
}
inline bool distanceField(const char *s, float &value) {
  if (!s || !*s) return false;
  unsigned whole = 0, tenth = 0; bool digit = false;
  while (*s >= '0' && *s <= '9') {
    digit = true; unsigned d = unsigned(*s++ - '0');
    if (whole > (450U - d) / 10U) return false;
    whole = whole * 10U + d;
  }
  if (!digit) return false;
  if (*s == '.') { ++s; if (*s < '0' || *s > '9') return false; tenth = unsigned(*s++ - '0'); }
  if (*s) return false;
  float cm = whole + tenth / 10.0f;
  if (!usableTrigger(cm)) return false;
  value = cm; return true;
}
inline bool fresh(bool seen, uint32_t now, uint32_t last, uint32_t limit) {
  return seen && uint32_t(now - last) < limit;
}
} // namespace Esg15

// Which alarm message is sent when several are waiting.
namespace EsgDeliveryPolicy {
enum class Kind : uint8_t { None, Test, Intrusion, Panic, Stop };
enum class Decision : uint8_t { Start, Queue, Merge };
inline Decision decide(Kind active, Kind next) {
  if (active == Kind::None || next == Kind::Stop) return Decision::Start;
  if (active == Kind::Stop) return next == Kind::Panic ? Decision::Start : next == Kind::Test ? Decision::Merge : Decision::Queue;
  if (next == active || uint8_t(next) < uint8_t(active)) return Decision::Merge;
  return Decision::Start; // a real alarm replaces a test, and panic replaces both
}
constexpr uint32_t LifetimeMs = 30000UL;
inline uint32_t retryDelay(uint8_t attempts) { return attempts < 2 ? 150UL : attempts < 4 ? 1000UL : 3000UL; }
} // namespace EsgDeliveryPolicy
