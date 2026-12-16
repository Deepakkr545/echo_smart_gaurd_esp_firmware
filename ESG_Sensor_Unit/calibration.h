#pragma once
#include "storage.h"

// Measures the empty area and sets the trigger line in front of the wall.
// It runs in the background; tick() must be called from loop().
namespace Calibration {
  enum class Result : uint8_t { None, Ok, TooFewReadings, Unsteady, OutOfRange, SaveFailed };

  bool start(Settings &settings, void (*finished)(bool ok));
  void tick();
  bool isRunning();
  int percent();

  // Raised when a run ends, so the app can tell a new result from an old one.
  uint32_t sequence();
  Result lastResult();
  const __FlashStringHelper *resultCode(); // for the app
  const __FlashStringHelper *resultText(); // for people
}
