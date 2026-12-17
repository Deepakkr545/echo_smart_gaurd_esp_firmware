#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <Schedule.h>
#include <WiFiClientSecure.h>
#include <lwip/dns.h>
#include <lwip/tcp.h>
#include <include/ClientContext.h> // needs lwip/tcp.h first
#include <memory>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "http_reader.h"
#include "telegram_trust_anchor.h"

namespace EsgDelivery {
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
// Telegram accepted the message. The answer repeats the whole message, so only
// its start is looked at: {"ok":true,"result":{"message_id":5,...
inline bool accepted(const char *body) {
  if (strncmp(body, "{\"ok\":true", 10)) return false;
  const char *id = strstr(body, "\"message_id\":");
  return id && digit(id[13]);
}
} // namespace EsgDelivery

namespace Esg06 {
using JsonSlice = EsgDelivery::Slice;
using EsgDelivery::field;
inline const char *ws(const char *p, const char *end) { return EsgDelivery::whitespace(p, end); }
inline bool skip(const char *&p, const char *end) { return EsgDelivery::jsonValue(p, end); }
inline bool literal(JsonSlice s, const char *v) { return s.a && size_t(s.b - s.a) == strlen(v) && memcmp(s.a, v, strlen(v)) == 0; }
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
// An update larger than the receive buffer can never be parsed. Return its ID
// from the truncated text so the caller can step past it.
inline int32_t firstUpdateId(const char *data) {
  const char *p = data ? strstr(data, "\"update_id\":") : nullptr;
  if (!p) return 0;
  p += 12;
  JsonSlice s; s.a = p; while (*p >= '0' && *p <= '9') ++p; s.b = p;
  int32_t id = 0; return updateNumber(s, id) ? id : 0;
}
} // namespace Esg06

namespace EsgP01Notify {
// Parse the Telegram Root CA PEM once per boot instead of every HTTPS call.
inline BearSSL::X509List &trustAnchors() {
  static BearSSL::X509List list(ESG_TELEGRAM_ROOT_CA);
  return list;
}
inline bool plain(uint8_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}
inline size_t encodedSize(const String &raw) {
  size_t n = 0;
  for (unsigned i = 0; i < raw.length(); ++i) n += plain(uint8_t(raw[i])) ? 1 : 3;
  return n;
}

// The TLS client of the core, with a TCP connection that was opened without
// waiting, and with a way to break off a handshake.
class Tls : public BearSSL::WiFiClientSecureCtx {
public:
  bool start(tcp_pcb *pcb, const char *host) {
    _client = new (std::nothrow) ClientContext(pcb, nullptr, nullptr);
    if (!_client) { tcp_abort(pcb); return false; }
    _client->ref();
    return _connectSSL(host);
  }
  // Safe while the handshake waits: it sees a closed connection and returns.
  void cut() { if (_client) { _client->abort(); _client->discard_received(); } }
  int room() { return WiFiClient::availableForWrite(); } // of the TCP connection, without waiting
  using BearSSL::WiFiClientSecureCtx::flush;
  void flush() override {} // a write must not wait until the server has confirmed it
};

// One connection to api.telegram.org that stays open. Name lookup, connecting,
// sending and receiving never wait. Only the handshake does. It ends at once
// when `urgent` says that something more important waits, and it is short when
// the server still knows the last session.
class Link {
public:
  enum class Event : uint8_t { None, Answer, Failed };
  typedef bool (*Check)();
  static constexpr uint32_t HandshakeMs = 4000UL, SetupMs = 4000UL;
  explicit Link(Check check) : urgent(check) {}

  bool closed() const { return state == State::Closed; }
  bool ready() const { return state == State::Ready; }
  bool mayOpen() const { return state == State::Closed && int32_t(millis() - openAfter) >= 0; }
  uint32_t idleMs() const { return millis() - since; }
  EsgHttp::Reader &answer() { return reader; }
  bool sentSomething() const { return started; } // of the last request

  void open() {
    if (state != State::Closed) return;
    enter(State::Resolving);
    found = failed = up = false;
    ip_addr_t known;
    const err_t r = dns_gethostbyname(host(), &known, [](const char *, const ip_addr_t *ip, void *arg) {
      Link *self = static_cast<Link *>(arg);
      if (self->state != State::Resolving) return;
      if (ip) { self->address = *ip; self->found = true; } else self->failed = true;
    }, this);
    if (r == ERR_OK) { address = known; found = true; }
    else if (r != ERR_INPROGRESS) failed = true;
  }
  // quick: open again at once, for a request that cannot wait for the current one.
  void close(bool quick = true) {
    if (pcb) { tcp_arg(pcb, nullptr); tcp_err(pcb, nullptr); tcp_abort(pcb); pcb = nullptr; }
    if (tls) { tls->stop(1); tls.reset(); } // keeps the session for the next time
    request = body = String(); reader.begin(0);
    if (!quick) { if (failures < 6) ++failures; openAfter = millis() + (1000UL << failures); }
    enter(State::Closed);
  }
  // body is sent in URL encoding, after the part of it that head already has.
  void send(String &&head, String &&text, size_t keep, uint32_t timeoutMs) {
    request = std::move(head); body = std::move(text);
    position = 0; started = false; limit = timeoutMs;
    reader.begin(keep);
    enter(State::Sending);
  }
  Event tick() {
    switch (state) {
      case State::Closed: case State::Ready:
        if (tls && !tls->connected()) close();
        return Event::None;
      case State::Resolving:
        if (found) connectTcp(); else if (failed || idleMs() > SetupMs) close(false);
        return Event::None;
      case State::Connecting:
        if (up && pcb) handshake(); else if (failed || idleMs() > SetupMs) close(false);
        return Event::None;
      case State::Sending: pump(); break;
      case State::Waiting: break;
    }
    uint8_t buffer[128];
    for (uint8_t n = 0; n < 8 && !reader.finished() && tls->available() > 0; ++n) {
      const int count = tls->read(buffer, sizeof(buffer));
      for (int i = 0; i < count; ++i) reader.feed(char(buffer[i]));
    }
    if (reader.finished()) {
      const bool good = reader.valid();
      if (good) failures = 0;
      request = body = String();
      enter(State::Ready);
      if (!good) { const bool sent = started; close(false); started = sent; return Event::Failed; }
      return Event::Answer;
    }
    if (idleMs() > limit || !tls->connected()) { const bool sent = started; close(false); started = sent; return Event::Failed; }
    return Event::None;
  }
private:
  enum class State : uint8_t { Closed, Resolving, Connecting, Ready, Sending, Waiting };
  static const char *host() { return "api.telegram.org"; }
  void enter(State next) { state = next; since = millis(); }
  void connectTcp() {
    pcb = tcp_new();
    if (!pcb) { close(false); return; }
    enter(State::Connecting);
    tcp_arg(pcb, this);
    tcp_err(pcb, [](void *arg, err_t) { Link *self = static_cast<Link *>(arg); if (self) { self->pcb = nullptr; self->failed = true; } });
    if (tcp_connect(pcb, &address, 443, [](void *arg, tcp_pcb *, err_t) -> err_t { if (arg) static_cast<Link *>(arg)->up = true; return ERR_OK; }) != ERR_OK) close(false);
  }
  void handshake() {
    if (urgent()) { close(); openAfter = millis() + 1000UL; return; }
    tcp_pcb *const ready = pcb; pcb = nullptr;
    tls.reset(new (std::nothrow) Tls());
    if (!tls) { tcp_abort(ready); close(false); return; }
    tls->setTrustAnchors(&trustAnchors()); tls->setBufferSizes(512, 512); tls->setSession(&session);
    tls->setSSLVersion(BR_TLS12, BR_TLS12);
    busy = true; interrupted = false;
    const uint32_t begun = millis();
    schedule_recurrent_function_us([this, begun]() {
      if (!busy) return false;
      interrupted = urgent();
      if (!interrupted && uint32_t(millis() - begun) < HandshakeMs) return true;
      tls->cut();
      return false;
    }, 1000);
    const bool ok = tls->start(ready, host());
    busy = false;
    if (!ok) { const bool later = interrupted; close(later); if (later) openAfter = millis() + 1000UL; return; }
    tls->keepAlive(20, 5, 3);
    enter(State::Ready);
  }
  void pump() {
    const char hex[] = "0123456789ABCDEF";
    while (tls->room() >= 600) {
      uint8_t chunk[240]; size_t n = 0;
      while (n + 3 <= sizeof(chunk) && position < request.length() + body.length()) {
        if (position < request.length()) { chunk[n++] = uint8_t(request[position++]); continue; }
        const uint8_t c = uint8_t(body[position++ - request.length()]);
        if (plain(c)) chunk[n++] = c; else { chunk[n++] = '%'; chunk[n++] = uint8_t(hex[c >> 4]); chunk[n++] = uint8_t(hex[c & 15]); }
      }
      if (!n) { state = State::Waiting; return; }
      started = true;
      if (tls->write(chunk, n) != n) { tls->cut(); return; } // tick() sees the closed connection
      tls->available(); // hands the record to TCP
    }
  }
  Check urgent;
  volatile State state = State::Closed;
  volatile bool found = false, failed = false, up = false;
  bool busy = false, interrupted = false, started = false;
  uint8_t failures = 0;
  uint32_t since = 0, openAfter = 0, limit = 0;
  ip_addr_t address{};
  tcp_pcb *volatile pcb = nullptr;
  std::unique_ptr<Tls> tls;
  BearSSL::Session session;
  String request, body;
  size_t position = 0;
  EsgHttp::Reader reader;
};

struct Job { String text; bool priority = false; uint8_t next = 0, preSendFailures = 0; uint16_t id = 0; uint32_t queuedAt = 0; };
class Queue {
  Job jobs[3]; uint8_t used = 0; uint16_t lastId = 0; String token, chats[3];
  void drop(uint8_t at) { for (uint8_t i = at + 1; i < used; ++i) jobs[i - 1] = jobs[i]; jobs[--used] = Job(); }
public:
  void clear() { while (used) drop(0); token = ""; for (auto &c : chats) c = ""; }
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
      drop(uint8_t(victim));
    }
    uint8_t at = used;
    if (priority) { while (at > 0 && !jobs[at - 1].priority) { jobs[at] = jobs[at - 1]; --at; } }
    jobs[at] = Job(); jobs[at].text = text; jobs[at].priority = priority; jobs[at].id = ++lastId;
    jobs[at].queuedAt = millis(); ++used; return true;
  }
  bool pending() const { return used != 0; }
  bool priorityPending() const { return used != 0 && jobs[0].priority; }
  uint8_t count() const { return used; }
  static uint32_t ttl(bool priority) { return priority ? 600000UL : 300000UL; }
  uint8_t expire(uint32_t now) {
    uint8_t expired = 0;
    for (uint8_t i = 0; i < used;) {
      if (uint32_t(now - jobs[i].queuedAt) < ttl(jobs[i].priority)) ++i; else { drop(i); ++expired; }
    }
    return expired;
  }
  // The first message and the chat it goes to now; null when nothing waits.
  const Job *front(String &chat) {
    while (used) {
      while (jobs[0].next < 3 && !chats[jobs[0].next].length()) ++jobs[0].next;
      if (jobs[0].next < 3) { chat = chats[jobs[0].next]; return &jobs[0]; }
      drop(0);
    }
    return nullptr;
  }
  // The message can have moved or expired while it was on its way.
  void finish(uint16_t id, bool again) {
    for (uint8_t i = 0; i < used; ++i) {
      if (jobs[i].id != id) continue;
      if (again && ++jobs[i].preSendFailures < 3) return;
      jobs[i].preSendFailures = 0;
      if (++jobs[i].next >= 3) drop(i);
      return;
    }
  }
};

// Sends the queued messages and, on the Sensor, waits for commands. Telegram
// holds the question for commands open and answers as soon as there is one, so a
// command arrives at once without asking all the time.
// The open connection takes about 6 KB. With too little memory for that beside
// the search for Buzzers (12 KB) it only asks every 20 seconds and closes again.
class Service {
public:
  static constexpr uint32_t StayHeap = 19000UL, AskHeap = 12500UL, SendHeap = 10500UL, OpenBlock = 4096UL, LeastHeap = 6000UL;
  static constexpr uint32_t PollSec = 50UL, RefusedPauseMs = 30000UL, BriefGapMs = 20000UL;
  static constexpr size_t MaxUpdateBytes = 4096;
  explicit Service(Link::Check urgent) : link(urgent) {}
  Queue queue;
  // Gives the memory back, for example to a phone that connects.
  void release() {
    if (link.closed()) return;
    if (request == Request::Send) queue.finish(sending, !link.sentSomething());
    request = Request::None;
    link.close();
    askAt = millis() + 3000UL;
  }
  bool deliveredPriority() const { return sentPriority; }

  // 1: a message was accepted, -1: one failed, 0: nothing to report.
  // commands: also wait for "/status"; onStatus is called when it arrives.
  int tick(const char *t, const char *a, const char *b, const char *c, bool priorityOnly, bool commands, void (*onStatus)()) {
    if (!queue.sync(t, a, b, c)) release();
    const uint32_t heap = ESP.getFreeHeap();
    if (WiFi.status() != WL_CONNECTED || heap < LeastHeap || (request == Request::Poll && !brief && heap < AskHeap)) { release(); return 0; }
    int result = 0;
    const auto event = link.tick();
    if (event != Link::Event::None) {
      const Request done = request;
      request = Request::None;
      const bool answered = event == Link::Event::Answer;
      const uint16_t status = answered ? link.answer().status() : 0;
      const bool closing = answered && link.answer().closing();
      if (status == 429 || status >= 500 || (done == Request::Poll && answered && status != 200)) { pausedAt = millis(); paused = true; }
      if (done == Request::Send) {
        const bool ok = status == 200 && EsgDelivery::accepted(link.answer().text());
        // Repeat only what Telegram certainly did not take.
        queue.finish(sending, !ok && (answered ? status == 429 : !link.sentSomething()));
        result = ok ? 1 : -1;
        sentPriority = ok && sendingPriority;
      } else if (done == Request::Poll) {
        if (brief) askAt = millis() + BriefGapMs;
        if (status == 200 && readUpdates(a, b, c) && onStatus) onStatus();
      }
      if (closing) link.close();
    }
    if (paused && uint32_t(millis() - pausedAt) >= RefusedPauseMs) paused = false;
    const bool send = !paused && (priorityOnly ? queue.priorityPending() : queue.pending());
    const bool ask = !paused && commands && !priorityOnly && int32_t(millis() - askAt) >= 0;
    if (send && request == Request::Poll) { link.close(); request = Request::None; }
    if (!send && !ask) { if (link.ready() && link.idleMs() > 2000UL) link.close(); return result; }
    if (link.mayOpen() && time(nullptr) > 100000 && heap >= (send ? SendHeap : AskHeap) && ESP.getMaxFreeBlockSize() >= OpenBlock) {
      brief = heap < StayHeap;
      link.open();
    }
    if (!link.ready() || request != Request::None) return result;
    if (send) startSend(t); else startPoll(t);
    return result;
  }
private:
  enum class Request : uint8_t { None, Send, Poll };
  void startSend(const char *token) {
    String chat;
    const Job *job = queue.front(chat);
    if (!job) return;
    String text = job->text;
    const uint32_t age = uint32_t(millis() - job->queuedAt);
    if (age >= 15000UL) text += String(F("\n\nDelayed notification: queued ")) + String(age / 1000UL) + F(" seconds ago.");
    String head;
    head.reserve(320);
    head += F("POST /bot"); head += token;
    head += F("/sendMessage HTTP/1.1\r\nHost: api.telegram.org\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: ");
    head += String(14 + chat.length() + encodedSize(text)); // "chat_id=" + chat + "&text="
    head += F("\r\n\r\nchat_id="); head += chat; head += F("&text=");
    sending = job->id; sendingPriority = job->priority;
    request = Request::Send;
    link.send(std::move(head), std::move(text), 96, 8000UL);
  }
  void startPoll(const char *token) {
    String head;
    head.reserve(240);
    head += F("GET /bot"); head += token;
    head += F("/getUpdates?allowed_updates=%5B%22message%22%5D&timeout="); head += String(brief ? 0UL : PollSec);
    head += F("&limit="); head += String(limit);
    head += F("&offset="); head += String(lastUpdate + 1);
    head += F(" HTTP/1.1\r\nHost: api.telegram.org\r\n\r\n");
    request = Request::Poll;
    link.send(std::move(head), String(), MaxUpdateBytes, (PollSec + 10UL) * 1000UL);
  }
  // True when one of the owner's chats asked for the status.
  bool readUpdates(const char *a, const char *b, const char *c) {
    bool asked = false;
    EsgHttp::Reader &answer = link.answer();
    if (answer.truncated()) {
      // Ask for one message at a time. If a single one is still too long, skip it.
      if (limit > 1) limit = 1;
      else if (const int32_t id = Esg06::firstUpdateId(answer.text())) lastUpdate = id;
    } else {
      limit = 5;
      Esg06::authorizedUpdates(answer.text(), answer.size(), lastUpdate, a, b, c, [&asked]() { asked = true; });
    }
    answer.begin(0); // free the text before the report is made
    return asked;
  }
  Link link;
  Request request = Request::None;
  uint16_t sending = 0;
  bool sendingPriority = false, sentPriority = false, paused = false;
  bool brief = false;
  uint32_t pausedAt = 0, askAt = 0;
  int32_t lastUpdate = 0;
  uint8_t limit = 5;
};
} // namespace EsgP01Notify
