#pragma once
#include <Arduino.h>

// Ultrasonic distance sensor. A hardware timer sends the pings and an
// interrupt times the echoes, so measuring never stops while the main loop is
// busy with the network. The loop reads the stored results when it returns.
namespace Sensor {
  enum class ReadingKind : uint8_t { Valid = 0, BlindZone = 1, Timeout = 2, OutOfRange = 3, Unknown = 4 };

  void begin();

  // Gives the next filtered reading, or false when none is waiting. The value
  // is -1 when the reading is not usable. Call until it returns false.
  bool pollDistanceCM(float &distanceCm);
  ReadingKind lastReadingKind();

  // Drops stored echoes, for example when arming.
  void discardPartial();

  // Echoes lost because the loop was away for longer than the store covers.
  uint32_t droppedSamples();
}
