#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include "esg_identity_protocol.h"
#include "storage_atomic.h"

// The time-limited permission to claim a device over its setup Wi-Fi.
// One phone holds the claim. An idle phone releases it after 30 seconds.
namespace EsgSetup {
constexpr uint32_t FreshWindowMs = 10UL * 60UL * 1000UL;
constexpr uint32_t RecoveryWindowMs = 5UL * 60UL * 1000UL;
constexpr uint32_t ActiveGraceMs = 2UL * 60UL * 1000UL;
constexpr uint32_t MaximumExtraMs = 5UL * 60UL * 1000UL;

struct State {
  uint32_t openedAt = 0, limit = 0, lastActivity = 0, client = 0;
  bool open = false;
};
inline State &state() { static State value; return value; }
inline void begin(uint32_t limitMs) {
  State &s = state();
  s.openedAt = s.lastActivity = millis();
  s.limit = limitMs; s.client = 0; s.open = true;
}
inline void close() { State &s = state(); s.open = false; s.client = 0; }
inline bool withinWindow() {
  State &s = state();
  if (!s.open) return false;
  const uint32_t now = millis(), age = uint32_t(now - s.openedAt);
  if (age < s.limit) return true;
  // Let a phone that is in the middle of setup finish.
  if (s.client && uint32_t(now - s.lastActivity) < ActiveGraceMs && age < s.limit + MaximumExtraMs) return true;
  close();
  return false;
}
inline void touch() { if (withinWindow()) state().lastActivity = millis(); }
inline bool claim(IPAddress ip) {
  State &s = state();
  const uint32_t c = static_cast<uint32_t>(ip);
  if (!c || !withinWindow()) return false;
  const uint32_t now = millis();
  if (s.client && s.client != c && uint32_t(now - s.lastActivity) < 30000UL) return false;
  s.client = c; s.lastActivity = now;
  return true;
}
inline bool claimActive(IPAddress ip) {
  const uint32_t c = static_cast<uint32_t>(ip);
  return c && withinWindow() && state().client == c;
}
} // namespace EsgSetup

// Optional code printed on a label. It proves that the phone and the real
// device see the same certificate, which a fake hotspot cannot do. It stays
// on the device after an erase, so the label remains correct.
namespace EsgSetupCode {
constexpr size_t Length = 12;
struct Record { char code[Length + 1]; };
inline Esg18::AtomicRecord<Record, 0x45534343UL> &store() {
  static Esg18::AtomicRecord<Record, 0x45534343UL> record("/esg-setup-code", "/esg-setup-code-stage");
  return record;
}
inline bool read(Record &r) {
  return store().read(r) == Esg18::ReadResult::Valid && r.code[Length] == 0 && strlen(r.code) == Length;
}
inline bool required() { Record r{}; return read(r); }
// Device and phone sign different text, so one proof cannot be replayed as the other.
inline String proof(const char *side, const String &epoch) {
  Record r{};
  if (!read(r) || !EsgRuntime::ready()) return String();
  return EsgIdentity::signWith(reinterpret_cast<const uint8_t *>(r.code), Length,
      String(F("esg-setup-code-v1:")) + side + ":" + epoch + ":" + EsgRuntime::certificateFingerprint());
}
// USB only, while the maker prepares the unit. Prints the existing code if there is one.
inline String createOrRead() {
  Record r{};
  if (!read(r)) {
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    uint8_t raw[Length]; ESP.random(raw, sizeof(raw));
    for (size_t i = 0; i < Length; ++i) r.code[i] = alphabet[raw[i] & 31];
    r.code[Length] = 0;
    if (!store().commit(r)) return String();
  }
  const String c(r.code);
  return c.substring(0, 4) + "-" + c.substring(4, 8) + "-" + c.substring(8);
}
} // namespace EsgSetupCode
