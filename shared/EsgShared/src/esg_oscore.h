#pragma once
#include <Arduino.h>
#include <bearssl/bearssl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Sensor to Buzzer commands: one small encrypted UDP packet each way.
//
// This is CoAP (RFC 7252) protected with OSCORE (RFC 8613): AES-CCM-16-64-128
// and HKDF-SHA-256. The keys come from the pair key both units already share.
//  - The Sensor picks a random ID context at every start, so a packet number
//    is never used twice with the same key and nothing is written to flash.
//  - A Buzzer that does not know that context yet answers with a random Echo
//    value (RFC 9175). The Sensor must repeat the command with it, so a packet
//    recorded earlier does nothing, even after the Buzzer has restarted.
//  - A repeated packet gets the stored answer. It is never carried out twice.
namespace EsgOscore {
constexpr uint16_t Port = 5683;
constexpr size_t MaxPacket = 512, TagSize = 8, KeySize = 16, IvSize = 13;
constexpr size_t IdSize = 4, ContextSize = 8, TokenSize = 4, EchoSize = 8, MaxReply = 48;
constexpr uint32_t EchoLifeMs = 10000UL;
constexpr uint8_t Post = 0x02, Changed = 0x44, Unauthorized = 0x81, Conflict = 0x89;

// ---- Byte writer that never passes its end -------------------------------------
struct Writer {
  uint8_t *data; size_t capacity, size = 0; bool ok = true;
  Writer(uint8_t *d, size_t c) : data(d), capacity(c) {}
  void put(const void *p, size_t n) {
    if (!ok || n > capacity - size) { ok = false; return; }
    if (n) memcpy(data + size, p, n);
    size += n;
  }
  void byte(uint8_t b) { put(&b, 1); }
  void cborBytes(const void *p, size_t n) { if (n > 23) { ok = false; return; } byte(uint8_t(0x40 | n)); put(p, n); }
};

// ---- OSCORE keys, nonce and encryption -----------------------------------------
struct Keys { uint8_t sensor[KeySize], buzzer[KeySize], iv[IvSize]; };

inline void expand(const uint8_t *secret, size_t secretSize, const uint8_t *salt, size_t saltSize, const uint8_t *id, size_t idSize,
                   const uint8_t *context, size_t contextSize, bool isKey, uint8_t *out) {
  uint8_t info[40];
  Writer w(info, sizeof(info));
  w.byte(0x85); w.cborBytes(id, idSize);
  if (context) w.cborBytes(context, contextSize); else w.byte(0xf6);
  w.byte(10); // AES-CCM-16-64-128
  if (isKey) { w.put("\x63Key", 4); w.byte(KeySize); } else { w.put("\x62IV", 3); w.byte(IvSize); }
  br_hkdf_context hkdf;
  br_hkdf_init(&hkdf, &br_sha256_vtable, salt, saltSize);
  br_hkdf_inject(&hkdf, secret, secretSize);
  br_hkdf_flip(&hkdf);
  br_hkdf_produce(&hkdf, info, w.size, out, isKey ? KeySize : IvSize);
}
inline void nonceFor(const uint8_t *iv, const uint8_t *id, size_t idSize, const uint8_t *piv, size_t pivSize, uint8_t *out) {
  memset(out, 0, IvSize);
  out[0] = uint8_t(idSize);
  memcpy(out + 8 - idSize, id, idSize);
  memcpy(out + IvSize - pivSize, piv, pivSize);
  for (size_t i = 0; i < IvSize; ++i) out[i] ^= iv[i];
}
// Works in place. Sealing appends the tag; opening checks it.
inline bool crypt(bool seal, const uint8_t *key, const uint8_t *nonce, const uint8_t *kid, size_t kidSize,
                  const uint8_t *piv, size_t pivSize, uint8_t *data, size_t size) {
  uint8_t external[24], aad[40];
  Writer e(external, sizeof(external));
  e.put("\x85\x01\x81\x0a", 4); e.cborBytes(kid, kidSize); e.cborBytes(piv, pivSize); e.byte(0x40);
  Writer a(aad, sizeof(aad));
  a.put("\x83\x68" "Encrypt0" "\x40", 11); a.cborBytes(external, e.size);
  if (!e.ok || !a.ok) return false;
  br_aes_small_ctrcbc_keys aes;
  br_ccm_context ccm;
  br_aes_small_ctrcbc_init(&aes, key, KeySize);
  br_ccm_init(&ccm, &aes.vtable);
  if (!br_ccm_reset(&ccm, nonce, IvSize, a.size, size, TagSize)) return false;
  br_ccm_aad_inject(&ccm, aad, a.size);
  br_ccm_flip(&ccm);
  br_ccm_run(&ccm, seal, data, size);
  if (seal) return br_ccm_get_tag(&ccm, data + size) == TagSize;
  return br_ccm_check_tag(&ccm, data + size) == 1;
}
inline size_t encodePiv(uint32_t sequence, uint8_t *out) {
  size_t n = 1;
  while (n < 4 && (sequence >> (8 * n))) ++n;
  for (size_t i = 0; i < n; ++i) out[i] = uint8_t(sequence >> (8 * (n - 1 - i)));
  return n;
}

// ---- What both units derive from their pair key ----------------------------------
inline void mac(const uint8_t *pairKey, const char *label, uint8_t *out) {
  br_hmac_key_context key; br_hmac_context ctx;
  br_hmac_key_init(&key, &br_sha256_vtable, pairKey, 32);
  br_hmac_init(&ctx, &key, 32);
  br_hmac_update(&ctx, label, strlen(label));
  br_hmac_out(&ctx, out);
}
struct Ids { uint8_t sensor[IdSize], buzzer[IdSize]; };
inline Ids idsFor(const uint8_t *pairKey) {
  uint8_t digest[32]; Ids ids;
  mac(pairKey, "ESG/oscore/ids/v1", digest);
  memcpy(ids.sensor, digest, IdSize); memcpy(ids.buzzer, digest + IdSize, IdSize);
  ids.sensor[0] |= 0x80; ids.buzzer[0] &= 0x7f; // never equal
  return ids;
}
inline void deriveKeys(const uint8_t *pairKey, const Ids &ids, const uint8_t *context, Keys &keys) {
  uint8_t master[32];
  mac(pairKey, "ESG/oscore/master/v1", master);
  expand(master, 32, nullptr, 0, ids.sensor, IdSize, context, ContextSize, true, keys.sensor);
  expand(master, 32, nullptr, 0, ids.buzzer, IdSize, context, ContextSize, true, keys.buzzer);
  expand(master, 32, nullptr, 0, nullptr, 0, context, ContextSize, false, keys.iv);
  memset(master, 0, sizeof(master));
}

// ---- CoAP options --------------------------------------------------------------------
constexpr unsigned OptionOscore = 9, OptionPath = 11, OptionEcho = 252;
inline void putOption(Writer &w, unsigned delta, const void *value, size_t size) {
  const uint8_t d = delta < 13 ? uint8_t(delta) : 13, l = size < 13 ? uint8_t(size) : 13;
  if (delta > 268 || size > 268) { w.ok = false; return; }
  w.byte(uint8_t((d << 4) | l));
  if (d == 13) w.byte(uint8_t(delta - 13));
  if (l == 13) w.byte(uint8_t(size - 13));
  w.put(value, size);
}
struct Options {
  const uint8_t *at, *end;
  unsigned number = 0;
  const uint8_t *value = nullptr; size_t size = 0;
  bool bad = false;
  Options(const uint8_t *data, size_t n) : at(data), end(data + n) {}
  bool next() {
    if (bad || at >= end || *at == 0xff) return false;
    const uint8_t head = *at++;
    unsigned delta = head >> 4, length = head & 15;
    for (unsigned *v : {&delta, &length}) {
      if (*v == 13) { if (at >= end) { bad = true; return false; } *v = 13u + *at++; }
      else if (*v > 13) { bad = true; return false; } // no longer ones are used here
    }
    if (length > size_t(end - at)) { bad = true; return false; }
    number += delta; value = at; size = length; at += length;
    return true;
  }
  // Payload after the 0xff marker; empty when there is none.
  const uint8_t *payload(size_t &n) const {
    if (at < end && *at == 0xff) { n = size_t(end - at) - 1; return at + 1; }
    n = 0; return end;
  }
};

// ---- Sensor side ------------------------------------------------------------------------
class Client {
 public:
  enum class Result : uint8_t { Ignore, Resend, Done };
  bool ready() const { return hasKeys; }
  void begin(const uint8_t *pairKey, const uint8_t *context) {
    ids = idsFor(pairKey); memcpy(idContext, context, ContextSize);
    deriveKeys(pairKey, ids, context, keys);
    hasKeys = true;
  }
  // Writes one command. Sending the same bytes again later is safe.
  size_t build(const char *path, const char *query, const uint8_t *echo, uint8_t *packet, size_t capacity) {
    if (!hasKeys || next == 0xffffffffUL) return 0;
    const uint32_t sequence = next++;
    pivSize = encodePiv(sequence, piv);
    ESP.random(token, sizeof(token)); ESP.random(messageId, sizeof(messageId));
    Writer w(packet, capacity);
    w.byte(0x40 | TokenSize); w.byte(Post); w.put(messageId, 2); w.put(token, TokenSize);
    uint8_t option[2 + 4 + ContextSize + IdSize];
    Writer o(option, sizeof(option));
    o.byte(uint8_t(0x18 | pivSize)); o.put(piv, pivSize); // key ID context and key ID follow
    o.byte(ContextSize); o.put(idContext, ContextSize); o.put(ids.sensor, IdSize);
    putOption(w, OptionOscore, option, o.size);
    w.byte(0xff);
    const size_t start = w.size;
    w.byte(Post);
    putOption(w, OptionPath, path, strlen(path));
    if (echo) putOption(w, OptionEcho - OptionPath, echo, EchoSize);
    if (query[0]) { w.byte(0xff); w.put(query, strlen(query)); }
    if (!o.ok || !w.ok || w.size + TagSize > capacity) return 0;
    uint8_t nonce[IvSize];
    nonceFor(keys.iv, ids.sensor, IdSize, piv, pivSize, nonce);
    if (!crypt(true, keys.sensor, nonce, ids.sensor, IdSize, piv, pivSize, packet + start, w.size - start)) return 0;
    return w.size + TagSize;
  }
  // Resend: repeat the command with the Echo value. Done: code and text are proven.
  Result receive(uint8_t *packet, size_t size, uint8_t *echo, uint8_t &code, char *text, size_t textCapacity) {
    if (size < 4 + TokenSize || packet[0] != (0x60 | TokenSize) || memcmp(packet + 2, messageId, 2) || memcmp(packet + 4, token, TokenSize)) return Result::Ignore;
    Options options(packet + 4 + TokenSize, size - 4 - TokenSize);
    bool isProtected = false, haveEcho = false;
    while (options.next()) {
      if (options.number == OptionOscore && options.size == 0) isProtected = true;
      else if (options.number == OptionEcho && options.size == EchoSize) { memcpy(echo, options.value, EchoSize); haveEcho = true; }
      else return Result::Ignore;
    }
    if (options.bad) return Result::Ignore;
    if (!isProtected) return packet[1] == Unauthorized && haveEcho ? Result::Resend : Result::Ignore;
    size_t n; uint8_t *body = const_cast<uint8_t *>(options.payload(n));
    if (n <= TagSize) return Result::Ignore;
    n -= TagSize;
    uint8_t nonce[IvSize];
    nonceFor(keys.iv, ids.sensor, IdSize, piv, pivSize, nonce);
    if (!crypt(false, keys.buzzer, nonce, ids.sensor, IdSize, piv, pivSize, body, n)) return Result::Ignore;
    if (n < 2 || body[1] != 0xff || n - 2 >= textCapacity) return Result::Ignore;
    code = body[0];
    memcpy(text, body + 2, n - 2); text[n - 2] = 0;
    return Result::Done;
  }
 private:
  bool hasKeys = false;
  Ids ids{}; Keys keys{};
  uint8_t idContext[ContextSize] = {};
  uint32_t next = 0;
  uint8_t messageId[2] = {}, token[TokenSize] = {}, piv[4] = {};
  size_t pivSize = 1;
};

// ---- Buzzer side: one of these for each linked Sensor --------------------------------------
class Session {
 public:
  enum class Result : uint8_t { Ignore, Answer, Command };
  // True when the packet names this pair key.
  static bool addressedTo(const uint8_t *pairKey, const uint8_t *packet, size_t size) {
    Header h;
    return parse(packet, size, h) && !memcmp(h.kid, idsFor(pairKey).sensor, IdSize);
  }
  // Command: carry out path and query, then call finish(). Answer: send reply as it is.
  Result receive(const uint8_t *pairKey, uint8_t *packet, size_t size, uint32_t now, String &path, String &query, uint8_t *reply, size_t &replySize) {
    Header h;
    if (!parse(packet, size, h)) return Result::Ignore;
    const Ids own = idsFor(pairKey);
    if (memcmp(h.kid, own.sensor, IdSize)) return Result::Ignore;
    const bool known = active && !memcmp(h.context, context, ContextSize);
    Keys fresh;
    if (!known) deriveKeys(pairKey, own, h.context, fresh);
    const Keys &use = known ? keys : fresh;
    uint8_t nonce[IvSize];
    nonceFor(use.iv, own.sensor, IdSize, h.piv, h.pivSize, nonce);
    uint8_t *body = packet + h.bodyAt;
    const size_t n = size - h.bodyAt - TagSize;
    if (!crypt(false, use.sensor, nonce, own.sensor, IdSize, h.piv, h.pivSize, body, n)) return Result::Ignore;
    if (known && h.sequence <= last) {
      if (h.sequence != last || !storedSize) return Result::Ignore;
      memcpy(reply, stored, storedSize); replySize = storedSize;
      return Result::Answer;
    }
    if (n < 2 || body[0] != Post) return Result::Ignore;
    Options options(body + 1, n - 1);
    const uint8_t *given = nullptr;
    path = "";
    while (options.next()) {
      if (options.number == OptionPath && options.size && !path.length()) { if (!text(options.value, options.size, path)) return Result::Ignore; }
      else if (options.number == OptionEcho && options.size == EchoSize) given = options.value;
      else return Result::Ignore;
    }
    size_t querySize; const uint8_t *rest = options.payload(querySize);
    if (options.bad || !path.length() || !text(rest, querySize, query)) return Result::Ignore;
    if (!known) {
      const bool live = echoSet && uint32_t(now - echoAt) < EchoLifeMs;
      if (!live || !given || memcmp(given, echo, EchoSize)) {
        // Keep an open value, so that repeated old packets cannot push it out.
        if (!live) { ESP.random(echo, EchoSize); echoAt = now; echoSet = true; }
        Writer w(reply, MaxReply);
        w.byte(0x60 | TokenSize); w.byte(Unauthorized); w.put(h.messageId, 2); w.put(h.token, TokenSize);
        putOption(w, OptionEcho, echo, EchoSize);
        replySize = w.size;
        return Result::Answer;
      }
      echoSet = false;
      keys = fresh; memcpy(context, h.context, ContextSize); active = true;
    }
    last = h.sequence; storedSize = 0;
    ids = own; header = h;
    return Result::Command;
  }
  size_t finish(uint8_t code, const char *message, uint8_t *reply) {
    Writer w(stored, sizeof(stored));
    w.byte(0x60 | TokenSize); w.byte(Changed); w.put(header.messageId, 2); w.put(header.token, TokenSize);
    putOption(w, OptionOscore, nullptr, 0);
    w.byte(0xff);
    const size_t start = w.size;
    w.byte(code); w.byte(0xff); w.put(message, strlen(message));
    if (!w.ok || w.size + TagSize > sizeof(stored)) return 0;
    uint8_t nonce[IvSize];
    nonceFor(keys.iv, ids.sensor, IdSize, header.piv, header.pivSize, nonce);
    if (!crypt(true, keys.buzzer, nonce, ids.sensor, IdSize, header.piv, header.pivSize, stored + start, w.size - start)) return 0;
    storedSize = uint8_t(w.size + TagSize);
    memcpy(reply, stored, storedSize);
    return storedSize;
  }
 private:
  struct Header {
    uint8_t messageId[2], token[TokenSize], piv[4], context[ContextSize], kid[IdSize];
    size_t pivSize, bodyAt; uint32_t sequence;
  };
  static bool parse(const uint8_t *p, size_t size, Header &h) {
    if (size < 4 + TokenSize || p[0] != (0x40 | TokenSize) || p[1] != Post) return false;
    memcpy(h.messageId, p + 2, 2); memcpy(h.token, p + 4, TokenSize);
    Options options(p + 4 + TokenSize, size - 4 - TokenSize);
    if (!options.next() || options.number != OptionOscore) return false;
    const uint8_t *v = options.value;
    h.pivSize = v && options.size ? v[0] & 7 : 0;
    if (h.pivSize < 1 || h.pivSize > 4 || options.size != 2 + h.pivSize + ContextSize + IdSize || v[0] != (0x18 | h.pivSize) || v[1 + h.pivSize] != ContextSize) return false;
    memcpy(h.piv, v + 1, h.pivSize);
    if (h.pivSize > 1 && !h.piv[0]) return false; // one spelling for each number
    memcpy(h.context, v + 2 + h.pivSize, ContextSize);
    memcpy(h.kid, v + 2 + h.pivSize + ContextSize, IdSize);
    h.sequence = 0;
    for (size_t i = 0; i < h.pivSize; ++i) h.sequence = (h.sequence << 8) | h.piv[i];
    if (options.next() || options.bad) return false;
    size_t n; const uint8_t *body = options.payload(n);
    if (n <= TagSize) return false;
    h.bodyAt = size_t(body - p);
    return true;
  }
  static bool text(const uint8_t *data, size_t n, String &out) {
    out = "";
    if (!out.reserve(n + 1)) return false;
    for (size_t i = 0; i < n; ++i) { if (!data[i]) return false; out += char(data[i]); }
    return true;
  }
  bool active = false, echoSet = false;
  uint8_t storedSize = 0;
  Ids ids{}; Keys keys{}; Header header{};
  uint8_t context[ContextSize] = {}, echo[EchoSize] = {}, stored[MaxReply] = {};
  uint32_t last = 0, echoAt = 0;
};
} // namespace EsgOscore
