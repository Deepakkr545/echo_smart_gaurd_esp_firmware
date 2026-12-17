#pragma once
#include <Arduino.h>
#include <bearssl/bearssl.h>
#include "esg_identity_store.h"
#include "esg_version.h"

namespace EsgPeer {
inline String hex(const uint8_t *bytes, size_t size) {
  const char digits[] = "0123456789abcdef";
  String out;
  if (!out.reserve(size * 2)) return String();
  for (size_t i = 0; i < size; ++i) { out += digits[bytes[i] >> 4]; out += digits[bytes[i] & 15]; }
  return out;
}
inline bool equal(const String &a, const String &b, size_t length) {
  if (a.length() != length || b.length() != length) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < length; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}
inline bool isHex(const String &a, size_t length) {
  if (a.length() != length) return false;
  for (size_t i = 0; i < length; ++i) if (!((a[i] >= '0' && a[i] <= '9') || (a[i] >= 'a' && a[i] <= 'f'))) return false;
  return true;
}
inline String nonce() {
  uint8_t bytes[16];
  ESP.random(bytes, sizeof(bytes));
  return hex(bytes, sizeof(bytes));
}
inline size_t keyCount() { return EsgRuntime::peerCount(); }
inline const uint8_t *keyAt(int index) {
  const auto *p=index<0?nullptr:EsgRuntime::peer(static_cast<size_t>(index));return p?p->key:nullptr;
}
inline String macFor(int index,const String &message) {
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
inline int matchingKey(const String &message,const String &proof) {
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
inline String field(const String &s) { return String(s.length()) + ":" + s; }
inline int digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}
inline bool decode(const String &s, String &out) {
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
// Value of one argument in "a=1&b=2"; empty when it is missing.
inline String queryValue(const String &query, const char *name) {
  const String wanted = String(name) + "=";
  for (size_t start = 0; start < query.length();) {
    int end = query.indexOf('&', start);
    if (end < 0) end = query.length();
    String value;
    if (query.substring(start, end).startsWith(wanted))
      return decode(query.substring(start + wanted.length(), end), value) ? value : String();
    start = end + 1;
  }
  return String();
}
#if ESG_LEGACY_PEER_HTTPS
inline String canonical(const String &path) {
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
#endif
} // namespace EsgPeer
