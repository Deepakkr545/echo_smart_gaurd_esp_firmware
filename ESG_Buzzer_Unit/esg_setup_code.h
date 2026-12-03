#pragma once
#include <Arduino.h>

// Local physical enrollment. The code is never sent over plaintext HTTP,
// printed to Serial, or used as a WPA passphrase. TLS must already be pinned.
namespace EsgSetupCode {
struct State {
  char digits[9] = {0};
  uint32_t started = 0;
  uint8_t failures = 0;
  bool redeemed = false;
};
inline State &state() { static State value; return value; }
inline void begin() {
  State &s = state();
  uint32_t randomValue;
  do { ESP.random(reinterpret_cast<uint8_t *>(&randomValue), sizeof(randomValue)); }
  while (randomValue >= 4200000000UL);
  snprintf(s.digits, sizeof(s.digits), "%08lu", (unsigned long)(randomValue % 100000000UL));
  s.started = millis();
  s.failures = 0;
  s.redeemed = false;
}
inline bool available() {
  const State &s = state();
  return s.digits[0] != 0 && s.failures < 5 && (uint32_t)(millis() - s.started) < 600000UL;
}
inline const char *display() { return available() ? state().digits : ""; }
inline bool redeemed() { return state().redeemed; }
inline bool verify(const String &candidate) {
  if (!available()) return false;
  uint8_t difference = candidate.length() == 8 ? 0 : 1;
  for (size_t i = 0; i < 8; ++i) {
    const char ch = i < candidate.length() ? candidate[i] : 0;
    difference |= (uint8_t)(ch ^ state().digits[i]);
  }
  if (difference != 0) { ++state().failures; return false; }
  // Permit one enrollment per AP session. Reboot to renew if interrupted.
  state().failures = 5;
  state().redeemed = true;
  return true;
}
}
