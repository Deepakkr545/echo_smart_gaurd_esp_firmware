#pragma once
#include <Arduino.h>
#include <time.h>
#include "storage_atomic.h"

// Mode sync between linked units, without the phone, the internet or the router.
//
// Every mode change gets a stamp: a revision that only goes up, and a small
// origin number that breaks a tie. Linked units swap their stamps inside the
// encrypted check they already exchange every few seconds (esg_oscore.h), so it
// needs no packet of its own and reaches only units that share a pair key.
// The higher stamp wins everywhere: a unit that was off takes the newest mode
// within one check after it is back.
//
// The revision is the time of the change in seconds when the clock is known,
// and always at least one more than the last one, so a later change wins and a
// wrong clock can never move a unit backwards. Flash is written only when the
// stamp changes.
namespace EsgMode {

struct Stamp {
  uint32_t rev = 0;
  uint16_t origin = 0;
  char mode = 0; // 'o' off, 'h' home, 'a' away (red_alert), 't' test; 0 = none yet
};

inline char code(const char *mode) {
  return !strcmp(mode, "off") ? 'o' : !strcmp(mode, "home") ? 'h' : !strcmp(mode, "red_alert") ? 'a' : !strcmp(mode, "test") ? 't' : 0;
}
inline const char *name(char c) {
  return c == 'o' ? "off" : c == 'h' ? "home" : c == 'a' ? "red_alert" : c == 't' ? "test" : "";
}
// Strict order: revision first, then origin. Equal stamps are the same change.
inline bool newer(const Stamp &a, const Stamp &b) {
  return a.mode && (a.rev != b.rev ? a.rev > b.rev : a.origin > b.origin);
}
// A unit's origin number, from its ID. Only used to break ties.
inline uint16_t originOf(const char *id) {
  uint32_t h = 2166136261UL;
  for (; *id; ++id) h = (h ^ uint8_t(*id)) * 16777619UL;
  return uint16_t(h ^ (h >> 16)) | 1U; // never 0
}

// "a" + 8 hex digits + 4 hex digits: 13 characters.
inline void encode(const Stamp &s, char out[14]) {
  snprintf(out, 14, "%c%08lx%04x", s.mode ? s.mode : '-', (unsigned long)s.rev, unsigned(s.origin));
}
inline bool decode(const char *text, size_t n, Stamp &s) {
  if (n != 13 || !name(text[0])[0]) return false;
  uint32_t rev = 0; uint16_t origin = 0;
  for (size_t i = 1; i < 13; ++i) {
    const char c = text[i];
    const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (v < 0) return false;
    if (i <= 8) rev = (rev << 4) | uint32_t(v); else origin = uint16_t((origin << 4) | v);
  }
  if (!rev || !origin) return false;
  s.mode = text[0]; s.rev = rev; s.origin = origin;
  return true;
}

inline Esg18::AtomicRecord<Stamp, 0x45534D53UL> &store() {
  static Esg18::AtomicRecord<Stamp, 0x45534D53UL> r("/esg-mode-sync", "/esg-mode-sync-stage", "/esg-mode-sync-bak");
  return r;
}
inline Stamp &current() { static Stamp s; return s; }

// At start: the stored stamp. A unit from before this feature gets one for its
// present mode with revision 1, so any real change wins over it.
inline void begin(const char *presentMode, const char *id) {
  Stamp s;
  if (store().read(s) == Esg18::ReadResult::Valid && s.mode && name(s.mode)[0]) { current() = s; return; }
  s = Stamp{}; s.mode = code(presentMode); s.rev = 1; s.origin = originOf(id);
  if (s.mode) current() = s; // saved with the first change, not now
}

inline uint32_t clockNow() {
  const time_t now = time(nullptr);
  return now > 1600000000 ? uint32_t(now) : 0;
}
// A revision from a phone is accepted up to a day ahead of a known clock.
inline bool plausible(uint32_t rev) {
  const uint32_t now = clockNow();
  return rev && rev != 0xffffffffUL && (!now || rev <= now + 86400UL);
}

// A change made on this unit (app, Telegram, button). requested = 0: none given.
// Returns false when requested is older than the stamp in force: a stale command.
inline bool stampLocal(const char *mode, uint32_t requested, const char *id) {
  Stamp &s = current();
  if (requested && (!plausible(requested) || requested < s.rev)) return false;
  Stamp next;
  next.mode = code(mode);
  if (!next.mode) return false;
  uint32_t rev = s.rev + 1;
  if (requested > rev) rev = requested;
  const uint32_t now = clockNow();
  if (!requested && now > rev) rev = now;
  next.rev = rev; next.origin = originOf(id);
  s = next;
  store().commit(s); // a failed save only means the stamp is learned again from a peer
  return true;
}

// A stamp from a linked unit. True when it is newer and must be applied here.
inline bool adoptFromPeer(const Stamp &peer) {
  if (!newer(peer, current()) || !plausible(peer.rev)) return false;
  current() = peer;
  store().commit(peer);
  return true;
}
} // namespace EsgMode
