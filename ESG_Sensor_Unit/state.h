#pragma once
#include "storage.h"

// Live state of the Sensor. Defined in ESG_Sensor_Unit.ino.
struct DeviceState {
  bool armed = false;               // never true without a calibration
  bool armedByNightMode = false;    // Night Mode armed it, so Night Mode may disarm it
  bool nightGuess = false;          // armed at start because the time was not known yet
  bool nightDisarmed = false;       // the owner disarmed during the night; wait until morning
  float lastDistanceCm = -1.0f;
  bool estopActive = false;
  uint32_t estopSince = 0, mutedSince = 0;
  uint32_t entryUntil = 0;          // 0 = no entry delay running
  uint32_t exitUntil = 0;           // 0 = no exit delay running
  bool announceExitEnd = false;
  uint32_t longestPauseMs = 0;      // longest pause between two looks at the echoes while watching

  bool calibrated() const;
  bool watching() const;            // a movement would raise the alarm now
  uint32_t estopRemainingSec() const;
  uint32_t exitRemainingSec() const;
  // An echo from inside the zone waits to be looked at. Network work that can
  // wait stops for it.
  bool movementWaiting() const;
};
extern DeviceState device;
extern Settings settings;

// The area in front of the Sensor and how well it measures (echo_policy.h).
#include "echo_policy.h"
namespace Echo {
  EsgEcho::Mode mode();
  float temperatureScale();   // 1 = as at calibration
  float triggerCm();          // the trigger line now, after temperature compensation
  float releaseCm();
  EsgEcho::Fault fault();
  bool responding();          // no hardware fault in the last pings
}
namespace Control {
  enum class ArmResult : uint8_t { Ok, NotCalibrated, Calibrating, SaveFailed };
  ArmResult arm(bool quiet);
  bool disarm(bool quiet);          // always disarms; false = not saved yet
  void setEmergencyStop(bool on);
  // Applies a mode that a linked unit reported as newer (mode_sync.h).
  void applyPeerMode(const char *mode);
}
