#pragma once
#include <Arduino.h>
#include <IPAddress.h>

constexpr uint8_t PIN_BUZZER = D5;
constexpr uint8_t PIN_BUTTON = D6;
constexpr uint8_t MAX_SENSORS = 5;

// The siren. The hardware timer in buzzer_driver.h owns the output; this
// describes what it is doing and why.
struct SirenState {
  bool active = false;
  bool real = false;            // a real alarm, not a test
  uint32_t startedAt = 0, durationMs = 0, lastAt = 0;
  int pattern = 1;
  const char *event = "unknown"; // intrusion, panic or test
  uint32_t alarms = 0;          // real alarms since the start
  uint32_t quietUntil = 0;      // silenced with the button; 0 = not
  bool estop = false;
  uint32_t estopSince = 0;
  uint32_t sounds = 0, soundAtUs = 0;
  uint32_t soundUs = 0;         // last alarm: from reading the packet to the sound
  uint32_t waitMs = 0;          // and the longest the packet can have waited before
};

// One entry per linked Sensor, at the same position as its pair key.
struct SensorInfo {
  String name, id;
  IPAddress address;
  int shortPattern = 0, shortSec = 0, longPattern = 0, longSec = 0, thresholdSec = 0;
  uint32_t seenAt = 0, ttlMs = 400000UL;
  bool seen = false;
  bool oldLink = false; // last heard over HTTPS, so its firmware is 1.4.0 or older
};

struct CallerInfo { uint8_t sensor = 0; uint32_t epoch = 0; bool used = false; };
