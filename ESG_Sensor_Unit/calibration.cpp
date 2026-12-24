#include "calibration.h"
#include "alarm_policy.h"
#include "config.h"
#include "sensor.h"
#include "echo_policy.h"
#include <time.h>

namespace Calibration {
using EsgEcho::Ping;

static Settings *target = nullptr;
static void (*onFinished)(bool) = nullptr;
static float samples[CALIBRATION_PING_COUNT];
static uint16_t counts[EsgEcho::PingKinds];
static int taken = 0, usable = 0;
static uint32_t startedAt = 0, runs = 0;
static Result result = Result::None;
static EsgEcho::Mode foundMode = EsgEcho::Mode::Wall;

bool isRunning() { return target != nullptr; }
int percent() { return taken * 100 / CALIBRATION_PING_COUNT; }
uint32_t sequence() { return runs; }
Result lastResult() { return result; }
EsgEcho::Mode lastMode() { return foundMode; }

// Every success reads "ok" so older apps keep working; the app learns the kind
// of area from detectMode in /status.
const __FlashStringHelper *resultCode() {
  switch (result) {
    case Result::Ok: return F("ok");
    case Result::TooFewReadings: return F("few");
    case Result::Unsteady: return F("unsteady");
    case Result::OutOfRange: return F("range");
    case Result::SaveFailed: return F("storage");
    case Result::Stuck: return F("stuck");
    case Result::NoResponse: return F("noresponse");
    case Result::Blind: return F("blind");
    default: return F("none");
  }
}
const __FlashStringHelper *resultText() {
  switch (result) {
    case Result::Ok:
      return foundMode == EsgEcho::Mode::Open ? F("Open area found. Set the trigger distance in the app and do a walk test.")
           : foundMode == EsgEcho::Mode::Mixed ? F("Several objects found. The trigger line is in front of the nearest one.")
           : F("Calibration complete.");
    case Result::TooFewReadings: return F("The readings were unclear. Keep the area empty and the Sensor still, then try again.");
    case Result::Unsteady: return F("The readings were not steady. Keep the area empty and the Sensor still.");
    case Result::OutOfRange: return F("Something is closer than about 40 cm. Move it or the Sensor.");
    case Result::SaveFailed: return F("The result could not be saved. Try again.");
    case Result::Stuck: return F("The echo line stays high. Check the Sensor wiring and module.");
    case Result::NoResponse: return F("The Sensor does not respond. Check its wiring and 5 V supply.");
    case Result::Blind: return F("The probe seems covered, wet or blocked. Clean it and clear the space in front.");
    default: return F("Not calibrated yet.");
  }
}

static Result evaluate(Settings &s) {
  const EsgEcho::Survey v = EsgEcho::survey(samples, usable, counts);
  switch (v.outcome) {
    case EsgEcho::Outcome::Stuck: return Result::Stuck;
    case EsgEcho::Outcome::NoResponse: return Result::NoResponse;
    case EsgEcho::Outcome::Blind: return Result::Blind;
    case EsgEcho::Outcome::Few: return Result::TooFewReadings;
    default: break;
  }
  float wall = v.background, trigger;
  if (v.mode == EsgEcho::Mode::Open) {
    // Keep the owner's earlier choice when it was already an open area.
    const bool keep = EsgEcho::modeOf(s.extra.detectMode) == EsgEcho::Mode::Open && Esg15::usableTrigger(s.triggerDistanceCm) &&
                      s.triggerDistanceCm <= OPEN_MAX_TRIGGER_CM;
    wall = 0; trigger = keep ? s.triggerDistanceCm : OPEN_DEFAULT_TRIGGER_CM;
  } else {
    trigger = wall - Esg15::safetyMargin(wall);
    if (!Esg15::usableTrigger(trigger)) return Result::OutOfRange;
  }
  const float oldWall = s.wallDistanceCm, oldTrigger = s.triggerDistanceCm;
  const uint32_t oldEpoch = s.lastCalibrationEpoch;
  const uint8_t oldMode = s.extra.detectMode;
  const time_t now = time(nullptr);
  s.wallDistanceCm = wall; s.triggerDistanceCm = trigger; s.extra.detectMode = uint8_t(v.mode);
  s.lastCalibrationEpoch = now > 100000 ? uint32_t(now) : 0;
  if (Storage::save(s)) { foundMode = v.mode; return Result::Ok; }
  s.wallDistanceCm = oldWall; s.triggerDistanceCm = oldTrigger; s.lastCalibrationEpoch = oldEpoch; s.extra.detectMode = oldMode;
  return Result::SaveFailed;
}

bool start(Settings &settings, void (*finished)(bool ok)) {
  if (isRunning()) return false;
  target = &settings; onFinished = finished;
  taken = usable = 0;
  for (auto &c : counts) c = 0;
  startedAt = millis();
  Sensor::discardPartial();
  return true;
}

// Looks at single pings (about 6 s), so open areas and clutter can be told apart.
void tick() {
  if (!isRunning()) return;
  float ping = -1.0f; uint16_t sentAt; bool early;
  while (taken < CALIBRATION_PING_COUNT && Sensor::pollPing(ping, sentAt, early)) {
    const Ping kind = Sensor::lastPingKind();
    ++counts[uint8_t(kind)];
    if (kind == Ping::Valid) samples[usable++] = ping;
    ++taken;
  }
  // The timer always stores something for every ping; the time limit only
  // guards against a stopped timer.
  if (taken < CALIBRATION_PING_COUNT && uint32_t(millis() - startedAt) < 15000UL) return;
  result = evaluate(*target);
  ++runs;
  target = nullptr;
  Serial.print(F("[CALIBRATION] ")); Serial.println(resultText());
  if (onFinished) onFinished(result == Result::Ok);
}
} // namespace Calibration
