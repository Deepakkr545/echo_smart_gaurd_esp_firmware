#pragma once
#include <Arduino.h>
#include <ESP8266WebServerSecure.h>

// Sends JSON in small pieces, so a status reply never needs one large block.
class JsonStream {
  BearSSL::ESP8266WebServerSecure &server;
  char buffer[512];
  size_t used = 0;
  bool first = true;
  void flush() { if (used) { server.sendContent(buffer, used); used = 0; yield(); } }
  void put(char c) { if (used == sizeof(buffer)) flush(); buffer[used++] = c; }
  void raw(const char *s) { while (*s) put(*s++); }
  void key(const __FlashStringHelper *k) {
    if (!first) put(',');
    first = false;
    if (!k) return;
    put('"'); PGM_P p = reinterpret_cast<PGM_P>(k);
    for (char c; (c = pgm_read_byte(p)); ++p) put(c);
    put('"'); put(':');
  }
public:
  explicit JsonStream(BearSSL::ESP8266WebServerSecure &s) : server(s) {
    server.sendHeader(F("Cache-Control"), F("no-store"));
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, F("application/json"), emptyString);
    put('{');
  }
  ~JsonStream() { put('}'); flush(); server.chunkedResponseFinalize(); }
  JsonStream(const JsonStream &) = delete;
  JsonStream &operator=(const JsonStream &) = delete;

  void text(const __FlashStringHelper *k, const char *v) {
    static const char hex[] = "0123456789abcdef";
    key(k); put('"');
    for (; *v; ++v) {
      const unsigned char c = static_cast<unsigned char>(*v);
      if (c == '"' || c == '\\') { put('\\'); put(char(c)); }
      else if (c < 32) { raw("\\u00"); put(hex[c >> 4]); put(hex[c & 15]); }
      else put(char(c));
    }
    put('"');
  }
  void text(const __FlashStringHelper *k, const String &v) { text(k, v.c_str()); }
  void flag(const __FlashStringHelper *k, bool v) { key(k); raw(v ? "true" : "false"); }
  void number(const __FlashStringHelper *k, int64_t v) { char b[24]; snprintf(b, sizeof(b), "%lld", static_cast<long long>(v)); key(k); raw(b); }
  void decimal(const __FlashStringHelper *k, float v, unsigned char places) { char b[24]; dtostrf(v, 1, places, b); key(k); raw(b); }
  void openArray(const __FlashStringHelper *k) { key(k); put('['); first = true; }
  void closeArray() { put(']'); first = false; }
  void openObject(const __FlashStringHelper *k = nullptr) { key(k); put('{'); first = true; }
  void closeObject() { put('}'); first = false; }
};
