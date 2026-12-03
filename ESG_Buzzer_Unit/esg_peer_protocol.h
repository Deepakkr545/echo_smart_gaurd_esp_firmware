#pragma once
#include <Arduino.h>
#include <bearssl/bearssl.h>
#include "esg_peer_secret_local.h"
// Optional physically provisioned distinct keys; no automatic key creation.
#if __has_include("esg_sensor_peer_keys_local.h")
#include "esg_sensor_peer_keys_local.h"
#endif

namespace EsgPeer {
static String hex(const uint8_t *bytes, size_t size) {
  const char digits[] = "0123456789abcdef";
  String out;
  if (!out.reserve(size * 2)) return String();
  for (size_t i = 0; i < size; ++i) { out += digits[bytes[i] >> 4]; out += digits[bytes[i] & 15]; }
  return out;
}
static bool equal(const String &a, const String &b, size_t length) {
  if (a.length() != length || b.length() != length) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < length; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}
static bool isHex(const String &a, size_t length) {
  if (a.length() != length) return false;
  for (size_t i = 0; i < length; ++i) if (!((a[i] >= '0' && a[i] <= '9') || (a[i] >= 'a' && a[i] <= 'f'))) return false;
  return true;
}
static String nonce() {
  uint8_t bytes[16];
  ESP.random(bytes, sizeof(bytes));
  return hex(bytes, sizeof(bytes));
}
static size_t keyCount() {
#if __has_include("esg_sensor_peer_keys_local.h")
  static_assert(sizeof(ESG_SENSOR_PEER_KEYS)/sizeof(ESG_SENSOR_PEER_KEYS[0])>=1 && sizeof(ESG_SENSOR_PEER_KEYS)/sizeof(ESG_SENSOR_PEER_KEYS[0])<=5,"Invalid Sensor key count");
  static_assert(sizeof(ESG_SENSOR_PEER_KEYS[0])==32,"Invalid Sensor key size");
  return sizeof(ESG_SENSOR_PEER_KEYS)/sizeof(ESG_SENSOR_PEER_KEYS[0]);
#else
  return 1;
#endif
}
static const uint8_t *keyAt(int index) {
  if (index<0 || static_cast<size_t>(index)>=keyCount()) return nullptr;
#if __has_include("esg_sensor_peer_keys_local.h")
  return ESG_SENSOR_PEER_KEYS[index];
#else
  return ESG_PEER_KEY;
#endif
}
static String macFor(int index,const String &message) {
  const uint8_t *secret=keyAt(index);
  if (!secret) return String();
  br_hmac_key_context key;
  br_hmac_context ctx;
  uint8_t digest[32];
  br_hmac_key_init(&key, &br_sha256_vtable, secret, 32);
  br_hmac_init(&ctx, &key, sizeof(digest));
  br_hmac_update(&ctx, message.c_str(), message.length());
  br_hmac_out(&ctx, digest);
  return hex(digest, sizeof(digest));
}
static int matchingKey(const String &message,const String &proof) {
  if (!isHex(proof,64)) return -1;
  int match=-1;
  for (size_t i=0;i<keyCount();++i) {
    if (equal(proof,macFor(static_cast<int>(i),message),64)) {
      if (match>=0) return -1;
      match=static_cast<int>(i);
    }
  }
  return match;
}
static String mac(const String &message) { return macFor(0,message); }
static String field(const String &s) { return String(s.length()) + ":" + s; }
static int digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}
static bool decode(const String &s, String &out) {
  out = "";
  if (!out.reserve(s.length() + 1)) return false;
  for (unsigned i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (c == '%') {
      if (i + 2 >= s.length()) return false;
      int a = digit(s[i+1]), b = digit(s[i+2]);
      if (a < 0 || b < 0) return false;
      c = (char)((a << 4) | b); i += 2;
    } else if (c == '+') c = ' ';
    if (c == 0) return false;
    out += c;
  }
  return true;
}
static String canonical(const String &path) {
  int question = path.indexOf('?');
  String out = field(question < 0 ? path : path.substring(0, question));
  if (question < 0) return out;
  unsigned start = question + 1;
  while (start < path.length()) {
    int end = path.indexOf('&', start);
    if (end < 0) end = path.length();
    String pair = path.substring(start, end);
    int eq = pair.indexOf('=');
    String key, value;
    if (eq < 1 || !decode(pair.substring(0, eq), key) || !decode(pair.substring(eq+1), value)) return String();
    out += field(key) + field(value);
    start = end + 1;
  }
  return out;
}
} // namespace EsgPeer
