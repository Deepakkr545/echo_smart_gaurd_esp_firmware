#pragma once
#include <Arduino.h>
#include <bearssl/bearssl.h>
#include "esg_identity_protocol.h"
#include "storage_atomic.h"

// Who may control this unit: one login and one key that all authorized phones
// share, and the Home PIN with which another account gets them.
//
// The unit never learns a PIN from a stranger and never gives anything away to
// one. Both sides prove that they know the PIN with SPAKE2 (RFC 9382, P-256):
// every exchange allows exactly one guess, also for a fake unit. The proof
// covers the certificate, so it cannot be passed on to another connection.
// The phone prepares the two curve points, which saves this unit half the work.
//
// Everything is one record that is replaced in one step. Its version only goes
// up, so an older login can never come back.
namespace EsgAccess {
constexpr size_t PointSize = 65;
constexpr uint32_t SessionMs = 30000UL;
constexpr uint8_t FreeTries = 5;

struct Record {
  uint32_t version;
  char user[20], login[24];
  uint8_t key[32];
  uint8_t home[16];           // all zero: no Home PIN yet
  uint8_t w[32];              // the PIN, stretched by the phone
  uint8_t wN[PointSize], minusWM[PointSize];
  uint8_t reserved[2];
};
static_assert(sizeof(Record) == 260, "no hidden padding in a stored record");

// The wait after wrong PINs: 15 minutes after the fifth, then up to 4 hours.
// It only stops new accounts. Phones that have access are never held up.
inline uint32_t lockMs(uint8_t fails) {
  if (fails < FreeTries) return 0;
  const uint8_t step = uint8_t(fails - FreeTries);
  return step >= 4 ? 4UL * 3600000UL : (15UL * 60000UL) << step;
}

struct State {
  uint32_t version = 0, lockedAt = 0, openedAt = 0;
  uint8_t home[16] = {}, y[32] = {}, pB[PointSize] = {};
  bool hasHome = false, open = false;
  uint8_t fails = 0;
  char *user = nullptr, *login = nullptr; // where the unit keeps the live login
};
inline State &state() { static State s; return s; }
inline Esg18::AtomicRecord<Record, 0x45534143UL> &store() {
  static Esg18::AtomicRecord<Record, 0x45534143UL> r("/esg-access", "/esg-access-stage");
  return r;
}
inline Esg18::AtomicRecord<uint32_t, 0x4553414CUL> &failStore() {
  static Esg18::AtomicRecord<uint32_t, 0x4553414CUL> r("/esg-access-lock", "/esg-access-lock-stage");
  return r;
}
inline bool allZero(const uint8_t *p, size_t n) {
  uint8_t any = 0;
  while (n--) any |= *p++;
  return any == 0;
}
inline void activate(const Record &r) {
  State &s = state();
  s.version = r.version;
  memcpy(s.home, r.home, sizeof(s.home));
  s.hasHome = !allZero(r.home, sizeof(r.home));
  s.open = false;
  memcpy(s.user, r.user, sizeof(r.user));
  memcpy(s.login, r.login, sizeof(r.login));
  memcpy(EsgRuntime::identityKey, r.key, sizeof(r.key));
}
// Call after the settings were read. Units from before 1.6 have no record yet
// and keep the login from their settings.
inline void begin(char (&user)[20], char (&login)[24]) {
  State &s = state();
  s.user = user; s.login = login;
  Record r{};
  auto result = Esg18::ReadResult::Unavailable;
  for (uint8_t i = 0; i < 3 && result == Esg18::ReadResult::Unavailable; ++i) { if (i) delay(100); result = store().read(r); }
  if (result == Esg18::ReadResult::Valid) activate(r);
  else if (result != Esg18::ReadResult::Missing) {
    // An older login must not work again. Opening pairing at the unit helps.
    user[0] = login[0] = 0;
    Serial.println(F("[ACCESS] Record unreadable; open pairing at the unit"));
  }
  uint32_t fails = 0;
  if (failStore().read(fails) == Esg18::ReadResult::Valid) s.fails = uint8_t(fails > 250 ? 250 : fails);
  s.lockedAt = millis(); // switching it off does not shorten the wait
  memset(&r, 0, sizeof(r));
}
inline bool save(const Record &r) {
  if (!store().commit(r)) return false;
  activate(r);
  return true;
}
inline uint32_t waitSeconds() {
  const State &s = state();
  const uint32_t lock = lockMs(s.fails), age = millis() - s.lockedAt;
  return age < lock ? (lock - age + 999UL) / 1000UL : 0;
}
inline void setFails(uint8_t fails) {
  State &s = state();
  if (s.fails == fails) return;
  s.fails = fails; s.lockedAt = millis();
  failStore().commit(uint32_t(fails));
}

// ---- SPAKE2, the side of the unit ------------------------------------------------
inline void hmac(const uint8_t *key, size_t size, const uint8_t *data, size_t length, uint8_t *out) {
  br_hmac_key_context k; br_hmac_context c;
  br_hmac_key_init(&k, &br_sha256_vtable, key, size);
  br_hmac_init(&c, &k, 32);
  br_hmac_update(&c, data, length);
  br_hmac_out(&c, out);
}
// The transcript of RFC 9382: each part after its length in 8 bytes.
struct Transcript {
  uint8_t data[8 * 6 + 80 + 3 * PointSize + 32];
  size_t size = 0;
  bool ok = true;
  void put(const void *p, size_t n) {
    if (!ok || n > 255 || size + 8 + n > sizeof(data)) { ok = false; return; }
    memset(data + size, 0, 8); data[size] = uint8_t(n);
    if (n) memcpy(data + size + 8, p, n);
    size += 8 + n;
  }
};
inline bool confirmations(const Transcript &t, uint8_t *phone, uint8_t *unit) {
  if (!t.ok) return false;
  uint8_t hash[32], keys[32];
  br_sha256_context sha; br_sha256_init(&sha); br_sha256_update(&sha, t.data, t.size); br_sha256_out(&sha, hash);
  br_hkdf_context kdf;
  br_hkdf_init(&kdf, &br_sha256_vtable, BR_HKDF_NO_SALT, 0);
  br_hkdf_inject(&kdf, hash + 16, 16);
  br_hkdf_flip(&kdf);
  br_hkdf_produce(&kdf, "ConfirmationKeys", 16, keys, sizeof(keys));
  hmac(keys, 16, t.data, t.size, phone);
  hmac(keys + 16, 16, t.data, t.size, unit);
  memset(hash, 0, sizeof(hash)); memset(keys, 0, sizeof(keys));
  return true;
}
inline bool same(const uint8_t *a, const uint8_t *b, size_t n) {
  uint8_t diff = 0;
  for (size_t i = 0; i < n; ++i) diff |= uint8_t(a[i] ^ b[i]);
  return diff == 0;
}

// First step: our share of the exchange. One curve calculation.
inline bool openExchange(const Record &r) {
  State &s = state();
  static const uint8_t one = 1;
  ESP.random(s.y, sizeof(s.y));
  s.y[0] &= 0x7f; s.y[31] |= 1; // below the group order and not zero
  memcpy(s.pB, r.wN, sizeof(s.pB));
  s.open = EsgRuntime::curveSum(s.pB, nullptr, &one, 1, s.y); // w*N + y*G
  s.openedAt = millis();
  return s.open;
}
// Second step: checks the phone's proof and makes ours. One curve calculation.
// The exchange is over afterwards, whatever the result.
enum class Result { Ok, Wrong, Expired };
inline Result finishExchange(const Record &r, const uint8_t *pA, const uint8_t *proof, uint8_t *answer) {
  State &s = state();
  if (!s.open || uint32_t(millis() - s.openedAt) > SessionMs) { s.open = false; return Result::Expired; }
  s.open = false;
  uint8_t k[PointSize], expected[32];
  memcpy(k, pA, sizeof(k));
  bool ok = EsgRuntime::curveSum(k, r.minusWM, s.y, sizeof(s.y), s.y); // y*(pA - w*M)
  memset(s.y, 0, sizeof(s.y));
  if (ok) {
    const String self = String(F("esg:")) + EsgRuntime::roleName() + ":" + EsgRuntime::certificateFingerprint();
    std::unique_ptr<Transcript> t(new(std::nothrow) Transcript);
    if (!t) return Result::Expired;
    t->put("", 0); t->put(self.c_str(), self.length());
    t->put(pA, PointSize); t->put(s.pB, PointSize); t->put(k, PointSize); t->put(r.w, sizeof(r.w));
    ok = confirmations(*t, expected, answer) && same(expected, proof, sizeof(expected));
    memset(t->data, 0, sizeof(t->data));
  }
  memset(k, 0, sizeof(k));
  return ok ? Result::Ok : Result::Wrong;
}
} // namespace EsgAccess
