/*
  =====================================================================
  calibration.cpp — Calibration Module (implementation)
  =====================================================================
*/

#include "calibration.h"
#include "esg_part15_policy.h"
#include "config.h"
#include "sensor.h"
#include <time.h>

namespace Calibration {

bool run(Settings &settings, void (*progressCallback)(int percent)) {
  Serial.println(F("[CALIBRATION] Starting. Ensure no-movement."));

  float samples[CALIBRATION_SAMPLE_COUNT];
  int validCount = 0;

  for (int i = 0; i < CALIBRATION_SAMPLE_COUNT; i++) {
    float reading = Sensor::readDistanceCM();
    if (reading > 0) {
      samples[validCount] = reading;
      validCount++;
    }

    int percent = ((i + 1) * 100) / CALIBRATION_SAMPLE_COUNT;
    Serial.print(F("[CALIBRATION] Progress: "));
    Serial.print(percent);
    Serial.println(F("%"));
    if (progressCallback != nullptr) {
      progressCallback(percent);
    }
  }

  float minValidNeeded = CALIBRATION_SAMPLE_COUNT * CALIBRATION_MIN_VALID_RATIO;
  if (validCount < minValidNeeded) {
    Serial.print(F("[CALIBRATION] FAILED — only "));
    Serial.print(validCount);
    Serial.print(F("/"));
    Serial.print(CALIBRATION_SAMPLE_COUNT);
    Serial.println(F(" readings were valid. Check sensor wiring/placement."));
    return false;
  }

  // --- Mean ---
  float sum = 0;
  for (int i = 0; i < validCount; i++) sum += samples[i];
  float mean = sum / validCount;

  // --- Standard deviation ---
  float varianceSum = 0;
  for (int i = 0; i < validCount; i++) {
    float diff = samples[i] - mean;
    varianceSum += diff * diff;
  }
  float stdDev = sqrt(varianceSum / validCount);

  // --- Discard outliers beyond 2 standard deviations, average the rest ---
  float filteredSum = 0;
  int filteredCount = 0;
  for (int i = 0; i < validCount; i++) {
    if (fabs(samples[i] - mean) <= (2.0f * stdDev) || stdDev < 0.001f) {
      filteredSum += samples[i];
      filteredCount++;
    }
  }

  if (filteredCount == 0) {
    // Shouldn't happen in practice (mean itself is always within 2*stdDev
    // of itself), but guard against it rather than divide by zero.
    Serial.println(F("[CALIBRATION] FAILED — no stable readings after outlier rejection."));
    return false;
  }

  float wallDistance = filteredSum / filteredCount;

  float triggerDistance = wallDistance - CALIBRATION_SAFETY_MARGIN_CM;
  if (!Esg15::usableTrigger(triggerDistance)) {
    Serial.println(F("[CALIBRATION] FAILED: usable trigger range unavailable; previous calibration retained."));
    return false;
  }

  settings.wallDistanceCm = wallDistance;
  settings.triggerDistanceCm = triggerDistance;
  time_t nowEpoch = time(nullptr);
  settings.lastCalibrationEpoch = (nowEpoch > 100000) ? (uint32_t)nowEpoch : 0; // 0 = time not synced yet

  bool saved = Storage::save(settings);

  Serial.print(F("[CALIBRATION] SUCCESS. Wall distance: "));
  Serial.print(wallDistance, 1);
  Serial.print(F(" cm. Trigger distance set to: "));
  Serial.print(triggerDistance, 1);
  Serial.println(F(" cm."));

  return saved;
}

} // namespace Calibration
