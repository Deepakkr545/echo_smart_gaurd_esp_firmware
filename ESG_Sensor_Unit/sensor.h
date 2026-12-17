#pragma once
#include <Arduino.h>

// Ultrasonic distance sensor. A hardware timer sends the pings and an
// interrupt times the echoes, so measuring never stops while the main loop is
// busy with the network. The loop reads the stored results when it returns.
namespace Sensor {
  enum class ReadingKind : uint8_t { Valid = 0, BlindZone = 1, Timeout = 2, OutOfRange = 3, Unknown = 4 };

  void begin();

  // Gives the next single ping: its distance, or a negative value, and the time
  // it was sent in units of 1.024 ms (see pingClock).
  // early: it followed the one before sooner than the normal pace.
  bool pollPing(float &cm, uint16_t &sentAt, bool &early);
  // An echo closer than this is followed by two quick pings; 0 = never.
  void watchZone(float cm);
  uint16_t pingClock();
  // Adds a ping to the filtered reading; true when a reading is complete.
  bool addToReading(float ping, float &distanceCm);
  // True when a stored ping that was not looked at yet is closer than this.
  bool closerPending(float cm);

  // Gives the next filtered reading, or false when none is waiting. The value
  // is -1 when the reading is not usable. Call until it returns false.
  bool pollDistanceCM(float &distanceCm);
  ReadingKind lastReadingKind();

  // Drops stored echoes, for example when arming.
  void discardPartial();

  // Echoes lost because the loop was away for longer than the store covers.
  uint32_t droppedSamples();
}
