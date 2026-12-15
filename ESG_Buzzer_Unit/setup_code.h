#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>

// Setup claim lease on the temporary AP. An uncommitted claim releases after
// 30s of inactivity so interrupted/retried mobile setups never get permanently locked.
namespace EsgSetupCode {
struct State {
  uint32_t lastActivity = 0;
  uint32_t client = 0;
  bool open = false;
};
inline State &state() { static State value; return value; }
inline void begin() {
  State &s = state();
  s.lastActivity = millis();
  s.client = 0;
  s.open = true;
}
inline void touch() {
  State &s = state();
  if (s.open) s.lastActivity = millis();
}
inline void close() {
  State &s = state();
  s.open = false;
  s.client = 0;
}
inline bool withinWindow() { return state().open; }
inline bool claim(IPAddress ip) {
  State &s = state();
  const uint32_t c = static_cast<uint32_t>(ip);
  if (!s.open || !c) return false;
  const uint32_t now = millis();
  if (s.client && s.client != c && uint32_t(now - s.lastActivity) < 30000UL) {
    return false;
  }
  s.client = c;
  s.lastActivity = now;
  return true;
}
inline bool claimActive(IPAddress ip) {
  State &s = state();
  const uint32_t c = static_cast<uint32_t>(ip);
  return s.open && c && (s.client == c || s.client == 0);
}
} // namespace EsgSetupCode
