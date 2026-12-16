#pragma once
#include <Arduino.h>

// The last few security events, kept through a restart. An alert that could
// not be sent before a power cut is reported after it.
namespace EventLog {
  enum class Kind : uint8_t { None, Intrusion, Sustained, Panic, Test };
  struct Entry { uint32_t epoch; uint8_t kind, notified, reserved[2]; };
  constexpr uint8_t Capacity = 12;

  void begin();
  void add(Kind kind);
  void markNotified();     // every stored alert has reached Telegram
  void service(bool idle); // writes to flash when no alarm is being delivered

  // n = 0 is the newest. Returns false when there is no such entry.
  bool get(uint8_t n, Entry &entry);
  const __FlashStringHelper *name(uint8_t kind);
  uint32_t unreportedSince(); // epoch of an alert from before this start, or 0
}
