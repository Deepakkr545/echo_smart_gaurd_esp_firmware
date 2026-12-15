/*
  =====================================================================
  calibration.cpp — Calibration Module (implementation)
  =====================================================================
*/

#include "calibration.h"
#include "esg_alarm_policy.h"
#include "config.h"
#include "sensor.h"
#include <time.h>

namespace Calibration {

static bool finishCalibration(Settings &settings, const float *samples, int validCount) {
  const float minValidNeeded = CALIBRATION_SAMPLE_COUNT * CALIBRATION_MIN_VALID_RATIO;
  if (validCount < minValidNeeded) {
    Serial.printf("[CALIBRATION] FAILED — only %d/%d readings were valid. Check sensor wiring/placement.\n",
                  validCount, CALIBRATION_SAMPLE_COUNT);
    return false;
  }

  float sorted[CALIBRATION_SAMPLE_COUNT];
  const int n = validCount <= CALIBRATION_SAMPLE_COUNT ? validCount : CALIBRATION_SAMPLE_COUNT;
  for (int i = 0; i < n; i++) sorted[i] = samples[i];
  for (int i = 1; i < n; i++) {
    const float key = sorted[i];
    int j = i - 1;
    while (j >= 0 && sorted[j] > key) { sorted[j + 1] = sorted[j]; j--; }
    sorted[j + 1] = key;
  }
  const int trim = n >= 10 ? (n / 10) : 0;
  float filteredSum = 0;
  int filteredCount = 0;
  for (int i = trim; i < n - trim; i++) {
    filteredSum += sorted[i];
    filteredCount++;
  }
  if (filteredCount == 0) {
    Serial.println(F("[CALIBRATION] FAILED — no stable readings after outlier rejection."));
    return false;
  }

  const float wallDistance = filteredSum / filteredCount;
  const float triggerDistance = wallDistance - CALIBRATION_SAFETY_MARGIN_CM;
  if (!Esg15::usableTrigger(triggerDistance)) {
    Serial.println(F("[CALIBRATION] FAILED: usable trigger range unavailable; previous calibration retained."));
    return false;
  }

  settings.wallDistanceCm = wallDistance;
  settings.triggerDistanceCm = triggerDistance;
  const time_t nowEpoch = time(nullptr);
  settings.lastCalibrationEpoch = (nowEpoch > 100000) ? (uint32_t)nowEpoch : 0;

  const bool saved = Storage::save(settings);
  Serial.printf("[CALIBRATION] SUCCESS. Wall=%.1f cm, Trigger=%.1f cm.\n", wallDistance, triggerDistance);
  return saved;
}

bool run(Settings &settings, void (*progressCallback)(int percent)) {
  Serial.println(F("[CALIBRATION] Starting. Ensure no-movement."));
  float samples[CALIBRATION_SAMPLE_COUNT];
  int validCount = 0;

  for (int i = 0; i < CALIBRATION_SAMPLE_COUNT; i++) {
    const float reading = Sensor::readDistanceCM();
    if (reading > 0) samples[validCount++] = reading;
    const int pct = ((i + 1) * 100) / CALIBRATION_SAMPLE_COUNT;
    Serial.printf("[CALIBRATION] Progress: %d%%\n", pct);
    if (progressCallback != nullptr) progressCallback(pct);
  }
  return finishCalibration(settings, samples, validCount);
}

static struct {
  bool running = false;
  Settings *settings = nullptr;
  void (*progressCb)(int) = nullptr;
  void (*finishCb)(bool) = nullptr;
  float samples[CALIBRATION_SAMPLE_COUNT];
  int sampleIdx = 0;
  int validCount = 0;
  int lastPercent = 0;
  uint32_t sampleStartedAt = 0;
} asyncCal;

bool isRunning() { return asyncCal.running; }
int percent() { return asyncCal.lastPercent; }

bool start(Settings &settings, void (*progressCallback)(int percent), void (*finishCallback)(bool ok)) {
  if (asyncCal.running) return false;
  asyncCal.running = true;
  asyncCal.settings = &settings;
  asyncCal.progressCb = progressCallback;
  asyncCal.finishCb = finishCallback;
  asyncCal.sampleIdx = 0;
  asyncCal.validCount = 0;
  asyncCal.lastPercent = 0;
  asyncCal.sampleStartedAt = millis();
  Sensor::discardPartial();
  Serial.println(F("[CALIBRATION] Async calibration started."));
  return true;
}

void tick() {
  if (!asyncCal.running || asyncCal.settings == nullptr) return;
  float reading = -1.0f;
  if (!Sensor::pollDistanceCM(reading)) {
    if (uint32_t(millis() - asyncCal.sampleStartedAt) < 1500UL) return;
    reading = -1.0f;
    Sensor::discardPartial();
  }
  if (reading > 0 && asyncCal.validCount < CALIBRATION_SAMPLE_COUNT) {
    asyncCal.samples[asyncCal.validCount++] = reading;
  }
  asyncCal.sampleIdx++;
  asyncCal.sampleStartedAt = millis();
  asyncCal.lastPercent = (asyncCal.sampleIdx * 100) / CALIBRATION_SAMPLE_COUNT;
  if (asyncCal.progressCb != nullptr) asyncCal.progressCb(asyncCal.lastPercent);

  if (asyncCal.sampleIdx >= CALIBRATION_SAMPLE_COUNT) {
    const bool ok = finishCalibration(*asyncCal.settings, asyncCal.samples, asyncCal.validCount);
    void (*doneCb)(bool) = asyncCal.finishCb;
    asyncCal.running = false;
    asyncCal.settings = nullptr;
    asyncCal.finishCb = nullptr;
    if (doneCb != nullptr) doneCb(ok);
  }
}

} // namespace Calibration
