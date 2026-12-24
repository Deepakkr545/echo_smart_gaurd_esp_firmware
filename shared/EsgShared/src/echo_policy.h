#pragma once
#include <stdint.h>
#include <algorithm>

// What the ultrasonic Sensor's pings mean, what the area in front of it looks
// like, and how the trigger line follows the air temperature. Pure logic, so
// the PC tests cover it.
//
// HW-ASSUMPTION (JSN-SR04T, not yet verified on the bench): after a trigger
// the module raises its echo line even when no echo returns, and lowers it
// after its own timeout. Then "alive, nothing there" (Open) differs from "no
// response" (wire, power or module fault). A module that stays silent without
// an echo cannot prove it is connected in an open area, so it is never treated
// as healthy there: it needs a background. An old echo proves nothing about
// now; only the pings in the current window count. See README, "Ultrasonic bench check".
namespace EsgEcho {

enum class Ping : uint8_t { Valid, Blind, Far, Open, NoResponse, Stuck };
constexpr uint8_t PingKinds = 6;

// The interrupt stores these instead of a width when it timed no echo.
constexpr uint16_t CodeNoRise = 0; // the echo line never rose after the trigger
constexpr uint16_t CodeOpen = 1;   // it rose, but no echo came back in time
constexpr uint16_t CodeStuck = 2;  // it was high all the time
constexpr uint16_t MinWidth = 3;   // real widths are stored as at least this

inline Ping classify(uint16_t width, float usPerCm, float minCm, float maxCm, float &cm) {
  cm = -1.0f;
  if (width == CodeNoRise) return Ping::NoResponse;
  if (width == CodeOpen) return Ping::Open;
  if (width == CodeStuck) return Ping::Stuck;
  const float d = float(width) / usPerCm;
  if (d < minCm) return Ping::Blind;
  if (d > maxCm) return Ping::Far;
  cm = d;
  return Ping::Valid;
}

// How the Sensor is set up. Wall: a steady background is always there.
// Open: nothing returns an echo, so a missing echo is normal. Mixed: several
// objects or moving clutter; the nearest recurring one is the background.
enum class Mode : uint8_t { Wall = 0, Open = 1, Mixed = 2 };
inline Mode modeOf(uint8_t stored) { return stored <= 2 ? Mode(stored) : Mode::Wall; }
inline const char *modeName(Mode m) { return m == Mode::Open ? "open" : m == Mode::Mixed ? "mixed" : "wall"; }
inline bool noEchoExpected(Mode m) { return m != Mode::Wall; }

// The last Window pings, by kind.
struct Quality {
  static constexpr uint8_t Window = 64; // about 4 seconds
  uint8_t ring[Window] = {};
  uint8_t at = 0, filled = 0;
  uint8_t count[PingKinds] = {};
  void add(Ping p) {
    if (filled == Window) --count[ring[at]]; else ++filled;
    ring[at] = uint8_t(p); ++count[uint8_t(p)];
    at = uint8_t((at + 1) % Window);
  }
  uint8_t pct(Ping p) const { return filled ? uint8_t(count[uint8_t(p)] * 100u / filled) : 0; }
  void reset() { *this = Quality(); }
};

enum class Fault : uint8_t { None = 0, Stuck, NoResponse, Blind, NoBackground };
inline const char *faultName(Fault f) {
  switch (f) {
    case Fault::Stuck: return "stuck";
    case Fault::NoResponse: return "noresponse";
    case Fault::Blind: return "blind";
    case Fault::NoBackground: return "nobackground";
    default: return "none";
  }
}
// Hardware faults are reported quickly; things weather causes (rain on the
// probe, condensation, a web) only when they last.
inline bool hardFault(Fault f) { return f == Fault::Stuck || f == Fault::NoResponse; }

// Judged only from the pings in the window: current evidence, never history.
inline Fault faultOf(const Quality &q, Mode m) {
  if (q.filled < 16) return Fault::None;
  if (q.pct(Ping::Stuck) >= 50) return Fault::Stuck;
  // Open Area Mode never turns "no response" into healthy.
  if (q.pct(Ping::NoResponse) >= 50) return Fault::NoResponse;
  if (q.pct(Ping::Blind) >= 50) return Fault::Blind;
  if (m == Mode::Wall && q.pct(Ping::Valid) < 30) return Fault::NoBackground;
  return Fault::None;
}

// Whether a filtered reading that has no distance is still a healthy one.
inline bool healthyWithoutEcho(Ping majority, Mode m) {
  return noEchoExpected(m) && (majority == Ping::Open || majority == Ping::Far);
}

// ---- Survey of the area (calibration) --------------------------------------
enum class Outcome : uint8_t { Ok, Few, Stuck, NoResponse, Blind };
struct Survey {
  Outcome outcome = Outcome::Few;
  Mode mode = Mode::Wall;
  float background = 0; // cm; 0 in an open area
};
// valid: the measured distances (sorted in place). counts: pings by kind.
inline Survey survey(float *valid, int nValid, const uint16_t (&counts)[PingKinds]) {
  Survey s;
  int total = 0;
  for (uint16_t c : counts) total += c;
  if (total < 20) return s;
  auto share = [&](int n) { return n * 100 / total; };
  if (share(counts[uint8_t(Ping::Stuck)]) >= 30) { s.outcome = Outcome::Stuck; return s; }
  if (share(counts[uint8_t(Ping::Blind)]) >= 30) { s.outcome = Outcome::Blind; return s; }
  std::sort(valid, valid + nValid);
  // Groups of echoes that lie close together. The nearest group that returns
  // in at least 15 % of the pings is the background.
  int nearestStart = -1, nearestSize = 0, groups = 0;
  for (int start = 0; start < nValid;) {
    int end = start + 1;
    while (end < nValid && valid[end] - valid[end - 1] <= std::max(5.0f, valid[end - 1] * 0.02f)) ++end;
    if (share(end - start) >= 15) { ++groups; if (nearestStart < 0) { nearestStart = start; nearestSize = end - start; } }
    start = end;
  }
  const int noEcho = counts[uint8_t(Ping::Open)] + counts[uint8_t(Ping::Far)] + counts[uint8_t(Ping::NoResponse)];
  if (nearestStart >= 0) {
    s.outcome = Outcome::Ok;
    s.background = valid[nearestStart + nearestSize / 2];
    const bool steady = groups == 1 && share(nearestSize) >= 60 && share(noEcho) < 25 &&
        valid[nearestStart + nearestSize - 1] - valid[nearestStart] <= std::max(8.0f, s.background * 0.03f);
    s.mode = steady ? Mode::Wall : Mode::Mixed;
    return s;
  }
  if (share(nValid) >= 15) { // scattered echoes, such as leaves: stay in front of the nearest ones
    s.outcome = Outcome::Ok; s.mode = Mode::Mixed; s.background = valid[nValid / 10];
    return s;
  }
  if (share(counts[uint8_t(Ping::Open)] + counts[uint8_t(Ping::Far)]) >= 50) {
    s.outcome = Outcome::Ok; s.mode = Mode::Open;
    return s;
  }
  s.outcome = share(counts[uint8_t(Ping::NoResponse)]) >= 50 ? Outcome::NoResponse : Outcome::Few;
  return s;
}

// ---- Temperature -------------------------------------------------------------
// Sound is faster in warm air, so a wall reads closer when it is warm. While
// the zone is quiet the wall's own echo shows that drift, and the trigger line
// moves with it. Limited to ±5 %, and only echoes near the wall count, so
// something standing in front of the wall can only make the line move closer
// (less sensitive), never set off an alarm.
struct WallTracker {
  float ref = 0, now = 0;
  void reset(float wall) { ref = now = wall > 0 ? wall : 0; }
  void sample(float cm, bool quiet) {
    if (ref <= 0 || !quiet || !(cm > 0) || cm < ref * 0.94f || cm > ref * 1.06f) return;
    now += (cm - now) / 64.0f;
  }
  float scale() const {
    if (ref <= 0 || now <= 0) return 1.0f;
    const float s = now / ref;
    return s < 0.95f ? 0.95f : s > 1.05f ? 1.05f : s;
  }
};

} // namespace EsgEcho
