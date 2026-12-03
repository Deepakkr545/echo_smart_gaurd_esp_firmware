/*
  =====================================================================
  sensor.h — Ultrasonic Sensor Module (public interface)
  =====================================================================
  DESIGN PRINCIPLE:
  Same as Display — main.ino never touches pulseIn() or raw GPIO timing
  directly. It just asks Sensor:: for a distance and gets back either a
  valid number or a clear "invalid" signal.

  SCOPE:
  Raw filtered distance reading only. No wall-ignore logic, no
  calibration, no alarm triggering yet — those come in later steps,
  built ON TOP of this reliable reading, not mixed into it.
  =====================================================================
*/

#ifndef SENSOR_H
#define SENSOR_H

#include <Arduino.h>

namespace Sensor {

  // Sets pin modes. Call once in setup().
  void begin();

  // Returns a filtered distance in centimeters.
  // Returns -1.0 if no valid reading could be obtained (timeout, or all
  // 3 samples were out of the valid sensor range).
  //
  // Calibration-only bounded cooperative wait on the interrupt engine.
  // The operational loop uses pollDistanceCM(), never waits for echo edges.
  float readDistanceCM();
  // Returns true only for a complete, newly filtered reading in any alarm state.
  bool pollDistanceCM(float &distanceCm);
  enum class ReadingKind : uint8_t { Valid=0, BlindZone=1, Timeout=2, OutOfRange=3, Unknown=4 };
  ReadingKind lastReadingKind();
  void discardPartial();

}

#endif // SENSOR_H
