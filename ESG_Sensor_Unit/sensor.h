#pragma once
#include <Arduino.h>
#include "echo_policy.h"

// Ultrasonic distance sensor. A hardware timer sends the pings and an
// interrupt times the echoes, so measuring never stops while the main loop is
// busy with the network. The loop reads the stored results when it returns.
namespace Sensor {
  // Timeout: the module did not respond (no echo line at all). Open: it
  // responded, but nothing within range returned an echo.
  enum class ReadingKind : uint8_t { Valid = 0, BlindZone = 1, Timeout = 2, OutOfRange = 3, Unknown = 4, Open = 5, Stuck = 6 };

  void begin();

  // Gives the next single ping: its distance, or a negative value, and the time
  // it was sent in units of 1.024 ms (see pingClock).
  // Negative: -1 no response, -2 too close, -3 too far, -4 no echo (open), -5 line stuck.
  // early: it followed the one before sooner than the normal pace.
  bool pollPing(float &cm, uint16_t &sentAt, bool &early);
  EsgEcho::Ping lastPingKind();          // of the ping pollPing gave last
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

  // The last 64 pings by kind, and when a real echo was measured last.
  const EsgEcho::Quality &quality();
  uint32_t lastEchoAgeMs();              // UINT32_MAX = never since start
  // Bench evidence for the HW-ASSUMPTION in echo_policy.h: time from trigger
  // to the echo line rising, and how long the line stayed high when no echo came.
  uint32_t riseLatencyUs();
  uint32_t noEchoPulseUs();

  // Drops stored echoes, for example when arming.
  void discardPartial();

  // Echoes lost because the loop was away for longer than the store covers.
  uint32_t droppedSamples();
}
