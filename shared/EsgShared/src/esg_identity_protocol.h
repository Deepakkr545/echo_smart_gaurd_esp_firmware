#pragma once
#include <Arduino.h>
#include <bearssl/bearssl.h>
#include "esg_identity_store.h"
namespace EsgIdentity {
inline bool validNonce(const String &s) {
  if (s.length() != 32) return false;
  for (size_t i = 0; i < s.length(); ++i) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
  return true;
}
inline String signWith(const uint8_t *secret, size_t size, const String &msg) {
  br_hmac_key_context key;
  br_hmac_context ctx;
  uint8_t digest[32];
  br_hmac_key_init(&key, &br_sha256_vtable, secret, size);
  br_hmac_init(&ctx, &key, sizeof(digest));
  br_hmac_update(&ctx, msg.c_str(), msg.length());
  br_hmac_out(&ctx, digest);
  const char digits[] = "0123456789abcdef";
  String result;
  if (!result.reserve(64)) return String();
  for (size_t i = 0; i < sizeof(digest); ++i) { result += digits[digest[i] >> 4]; result += digits[digest[i] & 15]; }
  return result;
}
inline String sign(const String &msg) {
  return EsgRuntime::ready() ? signWith(EsgRuntime::identityKey, sizeof(EsgRuntime::identityKey), msg) : String();
}
// Decode exactly 2*size lowercase hex characters.
inline bool fromHex(const String &text, uint8_t *out, size_t size) {
  if (text.length() != size * 2) return false;
  auto nibble = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  for (size_t i = 0; i < size; ++i) {
    const int a = nibble(text[2 * i]), b = nibble(text[2 * i + 1]);
    if (a < 0 || b < 0) return false;
    out[i] = uint8_t((a << 4) | b);
  }
  return true;
}
inline String toHex(const uint8_t *data, size_t size) {
  const char digits[] = "0123456789abcdef";
  String out;
  if (!out.reserve(size * 2)) return String();
  for (size_t i = 0; i < size; ++i) { out += digits[data[i] >> 4]; out += digits[data[i] & 15]; }
  return out;
}
inline String proof(const String &kind, const String &nonce) {
  return validNonce(nonce) ? sign("esg-identity-v1:" + kind + ":" + nonce) : String();
}
inline bool equalMac(const String &a, const String &b) {
  if (a.length() != 64 || b.length() != 64) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < 64; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}
// Random boot epoch distinguishes counters after a device restart.
inline String bootEpoch() {
  static String epoch;
  if (epoch.length() == 32) return epoch;
  uint8_t bytes[16];
  ESP.random(bytes, sizeof(bytes));
  const char digits[] = "0123456789abcdef";
  String value;
  if (!value.reserve(32)) return String();
  for (size_t i = 0; i < sizeof(bytes); ++i) {
    value += digits[bytes[i] >> 4]; value += digits[bytes[i] & 15];
  }
  if (value.length() == 32) epoch = value;
  return epoch;
}
}
