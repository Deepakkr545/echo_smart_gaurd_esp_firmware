#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include <memory>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "telegram_trust_anchor.h"

namespace EsgDelivery {
enum class Outcome : uint8_t { NotSent, Uncertain, Confirmed };
inline bool retryBeforeSend(Outcome outcome, uint8_t failures) {
  return outcome == Outcome::NotSent && failures < 3;
}
inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline const char *whitespace(const char *p, const char *e) {
  while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
  return p;
}
inline bool quoted(const char *&p, const char *e) {
  if (p == e || *p++ != '"') return false;
  while (p < e) {
    unsigned char c = *p++; if (c == '"') return true; if (c < 32) return false;
    if (c == '\\') {
      if (p == e) return false;
      char esc = *p++;
      if (esc == 'u') { for (unsigned i = 0; i < 4; ++i) { if (p == e) return false; char h = *p++; if (!digit(h) && !(h >= 'a' && h <= 'f') && !(h >= 'A' && h <= 'F')) return false; } }
      else if (!strchr("\"\\/bfnrt", esc) || !esc) return false;
    }
  }
  return false;
}
inline bool jsonValue(const char *&p, const char *e, unsigned depth = 0) {
  p = whitespace(p, e); if (p == e || depth > 16) return false;
  if (*p == '"') return quoted(p, e);
  if (*p == '{' || *p == '[') {
    bool obj = *p++ == '{'; char close = obj ? '}' : ']'; p = whitespace(p, e);
    if (p < e && *p == close) { ++p; return true; }
    while (p < e) {
      if (obj) { if (!quoted(p, e)) return false; p = whitespace(p, e); if (p == e || *p++ != ':') return false; }
      if (!jsonValue(p, e, depth + 1)) return false;
      p = whitespace(p, e); if (p == e) return false; if (*p == close) { ++p; return true; }
      if (*p++ != ',') return false;
      p = whitespace(p, e);
    }
    return false;
  }
  const char *const words[] = {"true", "false", "null"};
  for (const char *word : words) {
    size_t n = strlen(word); if (size_t(e - p) >= n && memcmp(p, word, n) == 0) { p += n; return true; }
  }
  if (*p == '-') ++p;
  if (p == e || !digit(*p)) return false;
  if (*p == '0') ++p; else while (p < e && digit(*p)) ++p;
  if (p < e && *p == '.') { ++p; if (p == e || !digit(*p)) return false; while (p < e && digit(*p)) ++p; }
  if (p < e && (*p == 'e' || *p == 'E')) { ++p; if (p < e && (*p == '+' || *p == '-')) ++p; if (p == e || !digit(*p)) return false; while (p < e && digit(*p)) ++p; }
  return true;
}
struct Slice { const char *a = nullptr; const char *b = nullptr; };
inline Slice field(Slice obj, const char *key) {
  Slice result; if (!obj.a || *obj.a != '{') return result;
  const char *p = whitespace(obj.a + 1, obj.b);
  while (p < obj.b && *p != '}') {
    const char *start = p; if (!quoted(p, obj.b)) return Slice();
    for (const char *q = start + 1; q < p - 1; ++q) if (*q == '\\') return Slice();
    bool match = size_t(p - start) == strlen(key) + 2 && !memcmp(start + 1, key, strlen(key));
    p = whitespace(p, obj.b); if (p == obj.b || *p++ != ':') return Slice();
    start = p = whitespace(p, obj.b); if (!jsonValue(p, obj.b)) return Slice();
    if (match) { if (result.a) return Slice(); result.a = start; result.b = p; }
    p = whitespace(p, obj.b); if (p == obj.b || *p == '}') break;
    if (*p++ != ',') return Slice();
    p = whitespace(p, obj.b);
  }
  return result;
}
inline bool confirmedJson(const char *body, size_t size) {
  const char *end = body + size; const char *p = whitespace(body, end); Slice root; root.a = p;
  if (p == end || *p != '{' || !jsonValue(p, end) || whitespace(p, end) != end) return false;
  root.b = p; Slice ok = field(root, "ok");
  if (!ok.a || ok.b - ok.a != 4 || memcmp(ok.a, "true", 4)) return false;
  Slice result = field(root, "result"); Slice id = field(result, "message_id");
  if (!id.a || id.a == id.b) return false;
  for (p = id.a; p < id.b; ++p) if (!digit(*p)) return false;
  return true;
}
inline char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
inline bool iequal(const char *a, const char *b) { while (*a && *b && lower(*a) == lower(*b)) { ++a; ++b; } return !*a && !*b; }
class Response {
  enum State { Status, Headers, Fixed, ChunkSize, Chunk, ChunkCR, ChunkLF, Trailers, Done, Bad };
  State state = Status; char line[512] = {}; size_t used = 0, meta = 0, bodyUsed = 0, remaining = 0;
  bool cr = false, lengthSeen = false, chunked = false, encodingSeen = false; size_t length = 0;
  char *body; size_t cap;
  void fail() { state = Bad; }
  bool number(const char *p, unsigned base, size_t &n) {
    if (!*p) return false;
    n = 0;
    while (*p) {
      unsigned d; char c = *p++;
      if (digit(c)) d = unsigned(c - '0');
      else if (base == 16 && lower(c) >= 'a' && lower(c) <= 'f') d = unsigned(lower(c) - 'a' + 10);
      else return false;
      if (d >= base || d > cap || n > (cap - d) / base) return false;
      n = n * base + d;
    }
    return true;
  }
  void finishLine() {
    line[used] = 0;
    if (state == Status) {
      if (used < 12 || (strncmp(line, "HTTP/1.0 ", 9) && strncmp(line, "HTTP/1.1 ", 9)) || strncmp(line + 9, "200", 3) || (used > 12 && line[12] != ' ')) { fail(); return; }
      state = Headers;
    } else if (state == Headers) {
      if (!used) {
        if (chunked && lengthSeen) { fail(); return; }
        if (chunked) state = ChunkSize;
        else if (lengthSeen && length) { remaining = length; state = Fixed; }
        else fail();
      } else {
        char *colon = strchr(line, ':'); if (!colon || colon == line) { fail(); return; }
        *colon++ = 0; while (*colon == ' ' || *colon == '\t') ++colon;
        char *end = colon + strlen(colon); while (end > colon && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
        if (iequal(line, "content-length")) { if (lengthSeen || !number(colon, 10, length)) { fail(); return; } lengthSeen = true; }
        else if (iequal(line, "transfer-encoding")) { if (chunked || !iequal(colon, "chunked")) { fail(); return; } chunked = true; }
        else if (iequal(line, "content-encoding")) { if (encodingSeen || !iequal(colon, "identity")) { fail(); return; } encodingSeen = true; }
      }
    } else if (state == ChunkSize) {
      if (!number(line, 16, remaining) || remaining > cap - bodyUsed) { fail(); return; }
      state = remaining ? Chunk : Trailers;
    } else if (state == Trailers) {
      if (!used) state = Done; else if (!strchr(line, ':')) fail();
    }
    used = 0;
  }
public:
  Response(char *buffer, size_t capacity) : body(buffer), cap(capacity) { if (!buffer || !capacity) fail(); }
  void feed(char c) {
    if (state == Done || state == Bad) return;
    if (state == Fixed || state == Chunk) {
      if (bodyUsed == cap || !remaining) { fail(); return; } body[bodyUsed++] = c;
      if (!--remaining) state = state == Fixed ? Done : ChunkCR;
      return;
    }
    if (state == ChunkCR) { state = c == '\r' ? ChunkLF : Bad; return; }
    if (state == ChunkLF) { state = c == '\n' ? ChunkSize : Bad; return; }
    if (++meta > 8192) { fail(); return; }
    if (cr) { cr = false; if (c != '\n') { fail(); return; } finishLine(); return; }
    if (c == '\r') { cr = true; return; }
    if (c == '\n' || ((unsigned char)c < 32 && c != '\t') || used >= sizeof(line) - 1) { fail(); return; }
    line[used++] = c;
  }
  bool finished() const { return state == Done || state == Bad; }
  bool confirmed() const { return state == Done && confirmedJson(body, bodyUsed); }
};
} // namespace EsgDelivery

namespace Esg06 {
struct JsonSlice { const char *a = nullptr, *b = nullptr; };
inline const char *ws(const char *p, const char *end) { while (p < end && (*p == ' ' || *p == '\r' || *p == '\n' || *p == '\t')) ++p; return p; }
inline bool strEnd(const char *&p, const char *end) {
  if (p == end || *p++ != '"') return false;
  while (p < end) {
    unsigned char c = *p++; if (c == '"') return true; if (c < 32) return false;
    if (c == '\\') {
      if (p == end) return false;
      char e = *p++;
      if (e == 'u') { for (int i = 0; i < 4; ++i) { if (p == end) return false; char h = *p++; if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F'))) return false; } }
      else if (!strchr("\"\\/bfnrt", e)) return false;
    }
  }
  return false;
}
inline bool skip(const char *&p, const char *end, unsigned depth = 0) {
  p = ws(p, end); if (p == end || depth > 16) return false;
  if (*p == '"') return strEnd(p, end);
  if (*p == '{' || *p == '[') {
    bool obj = *p++ == '{'; char close = obj ? '}' : ']'; p = ws(p, end); if (p < end && *p == close) { ++p; return true; }
    while (p < end) {
      if (obj) { if (!strEnd(p, end)) return false; p = ws(p, end); if (p == end || *p++ != ':') return false; }
      if (!skip(p, end, depth + 1)) return false;
      p = ws(p, end); if (p == end) return false; if (*p == close) { ++p; return true; } if (*p++ != ',') return false; p = ws(p, end);
    }
    return false;
  }
  const char *start = p; while (p < end && !strchr(" \r\n\t,]}", *p)) ++p; return p > start;
}
inline bool literal(JsonSlice s, const char *v) { return s.a && size_t(s.b - s.a) == strlen(v) && memcmp(s.a, v, strlen(v)) == 0; }
inline JsonSlice field(JsonSlice obj, const char *key) {
  if (!obj.a || *obj.a != '{') return JsonSlice();
  const char *p = ws(obj.a + 1, obj.b); JsonSlice result;
  while (p < obj.b && *p != '}') {
    const char *a = p; if (!strEnd(p, obj.b)) return JsonSlice();
    bool match = size_t(p - a) == strlen(key) + 2 && memcmp(a + 1, key, strlen(key)) == 0;
    p = ws(p, obj.b); if (p == obj.b || *p++ != ':') return JsonSlice(); p = ws(p, obj.b); a = p;
    if (!skip(p, obj.b)) return JsonSlice();
    if (match) { if (result.a) return JsonSlice(); result.a = a; result.b = p; }
    p = ws(p, obj.b); if (p == obj.b || *p == '}') break; if (*p++ != ',') return JsonSlice(); p = ws(p, obj.b);
  }
  return result;
}
inline bool updateNumber(JsonSlice s, int32_t &n) {
  if (!s.a || s.a == s.b) return false;
  uint32_t v = 0;
  for (const char *p = s.a; p < s.b; ++p) { if (*p < '0' || *p > '9' || v > (2147483647UL - uint32_t(*p - '0')) / 10UL) return false; v = v * 10 + uint32_t(*p - '0'); }
  if (v == 0 || v == 2147483647UL) return false;
  n = static_cast<int32_t>(v); return true;
}
inline bool configuredChat(JsonSlice s, const char *id) {
  if (!s.a || !id || !*id || !literal(s, id)) return false;
  const char *p = s.a; if (*p == '-') ++p; if (p == s.b) return false; while (p < s.b) { if (*p < '0' || *p > '9') return false; ++p; } return true;
}
template<class Callback> bool authorizedUpdates(const char *data, size_t length, int32_t &last, const char *one, const char *two, const char *three, Callback callback) {
  const char *end = data + length, *p = ws(data, end), *start = p;
  if (!skip(p, end) || ws(p, end) != end) return false;
  JsonSlice root; root.a = start; root.b = p; if (!literal(field(root, "ok"), "true")) return false;
  JsonSlice array = field(root, "result"); if (!array.a || *array.a != '[') return false;
  p = ws(array.a + 1, array.b);
  while (p < array.b && *p != ']') {
    JsonSlice entry; entry.a = p; if (!skip(p, array.b)) return false; entry.b = p;
    int32_t id = 0;
    if (updateNumber(field(entry, "update_id"), id) && id > last) {
      last = id; JsonSlice message = field(entry, "message"), chat = field(message, "chat"), chatId = field(chat, "id");
      if ((configuredChat(chatId, one) || configuredChat(chatId, two) || configuredChat(chatId, three)) && literal(field(message, "text"), "\"/status\"")) callback();
    }
    p = ws(p, array.b); if (p == array.b || *p == ']') break; if (*p++ != ',') return false; p = ws(p, array.b);
  }
  return true;
}
} // namespace Esg06

namespace EsgP01Notify {
// Parse the Telegram Root CA PEM once per boot instead of every HTTPS call.
inline BearSSL::X509List &trustAnchors() {
  static BearSSL::X509List list(ESG_TELEGRAM_ROOT_CA);
  return list;
}
inline String encode(const String &raw) {
  String out; out.reserve(raw.length() * 2); const char hex[] = "0123456789ABCDEF";
  for (unsigned i = 0; i < raw.length(); ++i) {
    const uint8_t c = static_cast<uint8_t>(raw[i]);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}
inline EsgDelivery::Outcome sendOne(const String &token, const String &chat, const String &text) {
  using EsgDelivery::Outcome;
  if (WiFi.status() != WL_CONNECTED || ESP.getFreeHeap() < 9000 || ESP.getMaxFreeBlockSize() < 4096) return Outcome::NotSent;
  BearSSL::WiFiClientSecure client;
  if (!client.setSSLVersion(BR_TLS12, BR_TLS12)) return Outcome::NotSent;
  client.setTrustAnchors(&trustAnchors()); client.setBufferSizes(512, 512); client.setTimeout(2200);
  if (!client.connect("api.telegram.org", 443)) { client.stop(); return Outcome::NotSent; }
  client.setTimeout(2200);
  const String path = String("/bot") + token + "/sendMessage?chat_id=" + encode(chat) + "&text=" + encode(text);
  constexpr size_t cap = 1536;
  if (ESP.getFreeHeap() < cap + 1800) { client.stop(); return Outcome::NotSent; }
  std::unique_ptr<char[]> buffer(new(std::nothrow) char[cap]);
  std::unique_ptr<EsgDelivery::Response> response(buffer ? new(std::nothrow) EsgDelivery::Response(buffer.get(), cap) : nullptr);
  if (!response || !path.length()) { client.stop(); return Outcome::NotSent; }
  String request;
  if (!request.reserve(path.length() + 112) || !request.concat("GET ") || !request.concat(path) ||
      !request.concat(" HTTP/1.1\r\nHost: api.telegram.org\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n")) {
    client.stop(); return Outcome::NotSent;
  }
  const unsigned long start = millis();
  if (client.print(request) != request.length()) { client.stop(); return Outcome::Uncertain; }
  while (!response->finished() && (client.connected() || client.available()) && millis() - start < 2200UL) {
    while (!response->finished() && client.available() && millis() - start < 2200UL) {
      const int v = client.read(); if (v < 0) break; response->feed(char(v));
    }
    yield();
  }
  const bool ok = response->confirmed();
  client.stop(); return ok ? Outcome::Confirmed : Outcome::Uncertain;
}
struct Job { String text; bool priority = false; uint8_t next = 0, preSendFailures = 0; uint32_t queuedAt = 0; };
class Queue {
  Job jobs[3]; uint8_t used = 0; String token, chats[3];
  uint32_t lastAttempt = 0; bool attempted = false; bool lastDeliveredPriority = false;
  void pop() { if (!used) return; for (uint8_t i = 1; i < used; ++i) jobs[i - 1] = jobs[i]; jobs[--used] = Job(); }
public:
  void clear() { while (used) pop(); token = ""; for (auto &c : chats) c = ""; attempted = false; lastDeliveredPriority = false; }
  bool sync(const char *t, const char *a, const char *b, const char *c) {
    if (token == t && chats[0] == a && chats[1] == b && chats[2] == c) return true;
    clear(); token = t; chats[0] = a; chats[1] = b; chats[2] = c; return false;
  }
  bool push(const String &text, bool priority, const char *t, const char *a, const char *b, const char *c) {
    sync(t, a, b, c);
    if (text.length() > 1536 || ESP.getFreeHeap() < 10000) return false;
    if (used == 3) {
      if (!priority) return false;
      int victim = -1; for (uint8_t i = 0; i < used; ++i) if (!jobs[i].priority) { victim = i; break; }
      if (victim < 0) return false;
      for (int i = victim + 1; i < used; ++i) jobs[i - 1] = jobs[i]; jobs[--used] = Job();
    }
    uint8_t at = used;
    if (priority) { while (at > 0 && !jobs[at - 1].priority) { jobs[at] = jobs[at - 1]; --at; } }
    jobs[at].text = text; jobs[at].priority = priority; jobs[at].next = 0; jobs[at].preSendFailures = 0;
    jobs[at].queuedAt = millis(); ++used; return true;
  }
  bool pending() const { return used != 0; }
  bool priorityPending() const { return used != 0 && jobs[0].priority; }
  bool deliveredPriority() const { return lastDeliveredPriority; }
  uint8_t count() const { return used; }
  static uint32_t ttl(bool priority) { return priority ? 600000UL : 300000UL; }
  uint8_t expire(uint32_t now) {
    uint8_t expired = 0;
    for (uint8_t i = 0; i < used;) {
      if (uint32_t(now - jobs[i].queuedAt) < ttl(jobs[i].priority)) { ++i; continue; }
      for (uint8_t j = i + 1; j < used; ++j) jobs[j - 1] = jobs[j];
      jobs[--used] = Job(); ++expired;
    }
    return expired;
  }
  int tick(const char *t, const char *a, const char *b, const char *c) {
    lastDeliveredPriority = false;
    if (!sync(t, a, b, c) || !used) return 0;
    const uint32_t now = millis();
    if (uint32_t(now - jobs[0].queuedAt) >= ttl(jobs[0].priority)) { pop(); return -1; }
    if (WiFi.status() != WL_CONNECTED) return 0;
    if (attempted && uint32_t(now - lastAttempt) < 1500UL) return 0;
    while (jobs[0].next < 3 && !chats[jobs[0].next].length()) ++jobs[0].next;
    if (jobs[0].next == 3) { pop(); return 0; }
    attempted = true;
    const uint32_t age = uint32_t(now - jobs[0].queuedAt);
    String message = jobs[0].text;
    if (age >= 15000UL) message += String("\n\nDelayed notification: queued ") + String(age / 1000UL) + " seconds ago.";
    const bool wasPriority = jobs[0].priority;
    const auto outcome = sendOne(token, chats[jobs[0].next], message);
    lastAttempt = millis();
    if (outcome == EsgDelivery::Outcome::NotSent && EsgDelivery::retryBeforeSend(outcome, ++jobs[0].preSendFailures)) return 0;
    jobs[0].preSendFailures = 0;
    ++jobs[0].next;
    if (jobs[0].next == 3) pop();
    if (outcome == EsgDelivery::Outcome::Confirmed) { lastDeliveredPriority = wasPriority; return 1; }
    return -1;
  }
};
} // namespace EsgP01Notify
