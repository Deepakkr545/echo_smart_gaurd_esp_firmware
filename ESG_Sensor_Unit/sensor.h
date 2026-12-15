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

  // Returns true only for a complete, newly filtered reading in any alarm state.
  bool pollDistanceCM(float &distanceCm);
  enum class ReadingKind : uint8_t { Valid=0, BlindZone=1, Timeout=2, OutOfRange=3, Unknown=4 };
  ReadingKind lastReadingKind();
  void discardPartial();

}

#endif // SENSOR_H
