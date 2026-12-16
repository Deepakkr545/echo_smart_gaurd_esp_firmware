#include "calibration.h"
#include "alarm_policy.h"
#include "config.h"
#include "sensor.h"
#include <algorithm>
#include <time.h>

namespace Calibration {
static Settings *target = nullptr;
static void (*onFinished)(bool) = nullptr;
static float samples[CALIBRATION_SAMPLE_COUNT];
static int taken = 0, usable = 0;
static uint32_t lastSampleAt = 0, runs = 0;
static Result result = Result::None;

bool isRunning() { return target != nullptr; }
int percent() { return taken * 100 / CALIBRATION_SAMPLE_COUNT; }
uint32_t sequence() { return runs; }
Result lastResult() { return result; }
const __FlashStringHelper *resultCode() {
  switch (result) {
    case Result::Ok: return F("ok");
    case Result::TooFewReadings: return F("few");
    case Result::Unsteady: return F("unsteady");
    case Result::OutOfRange: return F("range");
    case Result::SaveFailed: return F("storage");
    default: return F("none");
  }
}
const __FlashStringHelper *resultText() {
  switch (result) {
    case Result::Ok: return F("Calibration complete.");
    case Result::TooFewReadings: return F("Too few usable echoes. Check the wiring and point the Sensor at a flat surface.");
    case Result::Unsteady: return F("The readings were not steady. Keep the area empty and the Sensor still.");
    case Result::OutOfRange: return F("The wall must be about 0.4 to 4.5 m away.");
    case Result::SaveFailed: return F("The result could not be saved. Try again.");
    default: return F("Not calibrated yet.");
  }
}

static Result evaluate(Settings &s) {
  if (usable < CALIBRATION_SAMPLE_COUNT * CALIBRATION_MIN_VALID_RATIO) return Result::TooFewReadings;
  std::sort(samples, samples + usable);
  const int trim = usable / 10;
  const float low = samples[trim], high = samples[usable - 1 - trim];
  float sum = 0;
  for (int i = trim; i < usable - trim; ++i) sum += samples[i];
  const float wall = sum / float(usable - 2 * trim);
  if (high - low > std::max(4.0f, wall * 0.02f)) return Result::Unsteady;
  const float trigger = wall - Esg15::safetyMargin(wall);
  if (!Esg15::usableTrigger(trigger)) return Result::OutOfRange;

  const float oldWall = s.wallDistanceCm, oldTrigger = s.triggerDistanceCm;
  const uint32_t oldEpoch = s.lastCalibrationEpoch;
  const time_t now = time(nullptr);
  s.wallDistanceCm = wall; s.triggerDistanceCm = trigger;
  s.lastCalibrationEpoch = now > 100000 ? uint32_t(now) : 0;
  if (Storage::save(s)) return Result::Ok;
  s.wallDistanceCm = oldWall; s.triggerDistanceCm = oldTrigger; s.lastCalibrationEpoch = oldEpoch;
  return Result::SaveFailed;
}

bool start(Settings &settings, void (*finished)(bool ok)) {
  if (isRunning()) return false;
  target = &settings; onFinished = finished;
  taken = usable = 0;
  lastSampleAt = millis();
  Sensor::discardPartial();
  return true;
}

void tick() {
  if (!isRunning()) return;
  float reading = -1.0f;
  if (!Sensor::pollDistanceCM(reading) && uint32_t(millis() - lastSampleAt) < 1500UL) return;
  lastSampleAt = millis();
  if (reading > 0) samples[usable++] = reading;
  if (++taken < CALIBRATION_SAMPLE_COUNT) return;
  result = evaluate(*target);
  ++runs;
  target = nullptr;
  Serial.print(F("[CALIBRATION] ")); Serial.println(resultText());
  if (onFinished) onFinished(result == Result::Ok);
}
} // namespace Calibration
