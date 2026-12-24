#pragma once
#include "storage.h"
#include "echo_policy.h"

// Surveys the area in front of the Sensor: a wall, an open area or several
// objects, and sets the trigger line. It runs in the background; tick() must
// be called from loop().
namespace Calibration {
  enum class Result : uint8_t { None, Ok, TooFewReadings, Unsteady, OutOfRange, SaveFailed, Stuck, NoResponse, Blind };

  bool start(Settings &settings, void (*finished)(bool ok));
  void tick();
  bool isRunning();
  int percent();

  // Raised when a run ends, so the app can tell a new result from an old one.
  uint32_t sequence();
  Result lastResult();
  EsgEcho::Mode lastMode();                // of the last successful run
  const __FlashStringHelper *resultCode(); // for the app
  const __FlashStringHelper *resultText(); // for people
}
