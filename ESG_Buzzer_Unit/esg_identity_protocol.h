#pragma once
#include <Arduino.h>
#include <bearssl/bearssl.h>
#include "esg_runtime_provision.h"
namespace EsgIdentity {
static bool validNonce(const String &s) {
  if (s.length() != 32) return false;
  for (size_t i = 0; i < s.length(); ++i) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
  return true;
}
static String sign(const String &msg) {
  if(!EsgRuntime::ready())return String();
  br_hmac_key_context key;
  br_hmac_context ctx;
  uint8_t digest[32];
  br_hmac_key_init(&key, &br_sha256_vtable, EsgRuntime::identityKey, sizeof(EsgRuntime::identityKey));
  br_hmac_init(&ctx, &key, sizeof(digest));
  br_hmac_update(&ctx, msg.c_str(), msg.length());
  br_hmac_out(&ctx, digest);
  const char digits[] = "0123456789abcdef";
  String result;
  if (!result.reserve(64)) return String();
  for (size_t i = 0; i < sizeof(digest); ++i) { result += digits[digest[i] >> 4]; result += digits[digest[i] & 15]; }
  return result;
}
static String proof(const String &kind, const String &nonce) {
  return validNonce(nonce) ? sign("esg-identity-v1:" + kind + ":" + nonce) : String();
}
static bool equalMac(const String &a, const String &b) {
  if (a.length() != 64 || b.length() != 64) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < 64; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}
// Random boot epoch distinguishes counters after a device restart.
static String bootEpoch() {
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
static String alarmProof(const String &kind, const String &nonce, const String &active, const String &count) {
  return validNonce(nonce) ? sign("esg-alarm-v1:" + kind + ":" + nonce + ":" + active + ":" + count) : String();
}
}
