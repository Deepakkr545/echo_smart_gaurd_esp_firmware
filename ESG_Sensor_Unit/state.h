#pragma once
#include "storage.h"

// Live state of the Sensor. Defined in ESG_Sensor_Unit.ino.
struct DeviceState {
  bool armed = false;
  bool armedByNightMode = false;    // Night Mode armed it, so Night Mode may disarm it
  bool nightGuess = false;          // armed at start because the time was not known yet
  bool nightDisarmed = false;       // the owner disarmed during the night; wait until morning
  float lastDistanceCm = -1.0f;
  bool estopActive = false;
  uint32_t estopSince = 0, mutedSince = 0;
  uint32_t entryUntil = 0;          // 0 = no entry delay running
  uint32_t exitUntil = 0;           // 0 = no exit delay running
  bool announceExitEnd = false;

  bool calibrated() const;
  bool watching() const;            // a movement would raise the alarm now
  uint32_t estopRemainingSec() const;
};
extern DeviceState device;
extern Settings settings;

namespace Control {
  enum class ArmResult : uint8_t { Ok, NotCalibrated, Calibrating, SaveFailed };
  ArmResult arm(bool quiet);
  bool disarm(bool quiet);          // always disarms; false = not saved yet
  void setEmergencyStop(bool on);
}
